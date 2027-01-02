#include "diag/print.hpp"
#include "process.hpp"
#include "thread.hpp"
#include "storage.hpp"
#include "syscall.hpp"
#include "sched/cpu.hpp"
#include "ipc/port.hpp"
#include "ipc/route.hpp"
#include "sched/scheduler.hpp"
#include "sched/words.hpp"
#include "construct.hpp"
#include <xc/memory.hpp>
#include "diag/trace.hpp"
#include "loader.hpp"

namespace kernel {
using namespace xc::abi;

namespace {
Process *root_task;
using Readers = vm::SharedMetadataPool<LocalReaders>;
[[clang::no_destroy]] constinit TaskStorage<ProcessGate> process_storage;
[[clang::no_destroy]] constinit TaskStorage<ThreadCell> thread_storage;
// Producers only post immutable records. The initial task gate protects
// the detached FIFO and the act of filling a waiting receive queue.
constinit index::Inbox<Lifecycle> pending;
constinit index::LocalQueue<Lifecycle> lifecycle;
[[clang::no_destroy]] constinit vm::OwnedFrame clock_page;

// Prepare the private startup record. Binding and publication happen later.
Status prepare_startup(Process &process, Initial &start, vm::Space *source = nullptr,
                       u64 context = 0) {
    start.pid = process.id;
    start.fsgsbase = arch::fsgsbase;
    auto &space = process.space;
    if (!start.clock_address) {
        auto address = space.expose({clock_page.get(), page_size});
        if (!address)
            return address.error();
        start.clock_address = *address;
    }
    // The fork path inherits the mapping at its original virtual address.
    if (space.physical(start.clock_address) != clock_page.get())
        return Status::no_memory;
    const auto size = align_up(sizeof(start) + start.context_bytes);
    if (!process.startup)
        process.startup = space.find(size);
    const auto base = process.startup;
    if (!base)
        return Status::no_memory;
    if (auto rc = space.insert({base, base + size, Access::read, Access::read, vm::Use::startup});
        rc != Status::ok)
        return rc;

    // The payload is opaque. Frames need not be physically adjacent.
    // The unpublished process owns all pages on a short or bad copy.
    usize copied = 0;
    for (usize offset = 0; offset < size; offset += page_size) {
        const auto pa = space.physical(base + offset);
        if (!pa)
            return Status::no_memory;
        auto *page = vm::direct(pa);
        const auto prefix = offset ? 0 : sizeof(start);
        if (prefix)
            memcpy(page, &start, prefix);
        const auto n = min(page_size - prefix, start.context_bytes - copied);
        if (n && (!source || !source->copy_from(page + prefix, context + copied, n)))
            return Status::fault;
        copied += n;
    }
    return Status::ok;
}

void recycle(Process &p) {
    if (p.parent || p.members.first || p.children.first)
        panic("recycling a referenced process");
    process_storage.release(p);
}

void release(Process &p) {
    if (!__atomic_sub_fetch(&p.references, 1, __ATOMIC_ACQ_REL))
        recycle(p);
}

// The binding belongs to the live process, then to a waiting parent.
// Unpublish before dropping it. Lifecycle delivery needs no child gate.
void withdraw(Process &p) {
    process_storage.withdraw(p);
    release(p);
}

void announce(Lifecycle &record, TaskGuard &state) {
    if (!pending.post(record))
        panic("duplicate process event");
    // The consumer can now recycle the subject. Never wait for it.
    if (state.contains(Owner{*root_task}))
        pump(*root_task, state);
    else
        retry_lifecycle();
}

// A draft owns its unpublished payload across VM work and rolls back
// a partial address space. No lookup can observe the draft.
class NewProcess {
    TaskGuard &state_;
    Result<Process *> slot_;

  public:
    explicit NewProcess(TaskGuard &state) : state_(state), slot_(process_storage.create()) {
        if (!slot_)
            return;
        auto &p = **slot_;
        p.gate = process_storage.lookup(TaskId{p.id}.index());
        p.readers = Readers::take();
        if (!p.readers) {
            recycle(p);
            slot_ = std::unexpected(Status::no_memory);
        }
    }

    NewProcess(const NewProcess &) = delete;
    NewProcess &operator=(const NewProcess &) = delete;

    ~NewProcess() {
        if (slot_ && *slot_) {
            RetiredRegions retired;
            (*slot_)->reset(state_, retired);
            recycle(**slot_);
        }
    }

    explicit operator bool() const { return slot_.has_value(); }

    Status error() const { return slot_.error(); }

    Process &operator*() const { return **slot_; }

    void commit() noexcept { *slot_ = nullptr; }
};

void drop_draft(Thread *thread) {
    thread_storage.release(*thread);
}

using NewThread = UniqueResource<Thread *, drop_draft>;

Result<NewThread> reserve_thread(Process &p) {
    auto reserved = thread_storage.create();
    if (!reserved)
        return std::unexpected(reserved.error());
    auto *thread = *reserved;
    thread->process = &p;
    NewThread draft{thread};
    if (!thread->affinity.prepare(arch::cpu_count()))
        return std::unexpected(Status::no_memory);
    return draft;
}

void start_thread(Thread *thread) {
    auto &p = *thread->process;
    thread->queue.cq->thread = {thread->id, 0, thread->affinity.word(0)};
    p.members.push(*thread);
    thread_storage.publish(*thread).owner.set(p.gate);
    ++p.thread_count;
    ++p.live_threads;
    sched::Cpu::local().threads.credit();
    make_ready(*thread);
}

Result<NewThread> build_thread(Process &p, u64 entry, u64 arg, TaskGuard &state,
                               ThreadStorage storage = {}) {
    if (p.thread_count >= p.limits.threads)
        return std::unexpected(Status::limit);
    auto reserved = reserve_thread(p);
    if (!reserved)
        return std::unexpected(reserved.error());
    auto thread = std::move(*reserved);
    // A null directory owner hides this thread. Other threads can still
    // stop this process while we construct the stack and queue pair.
    const auto status = state.unlocked(Owner{p}, [&] {
        if (!p.space.physical(entry, Access::execute)) {
            // Diagnose only failed resolutions. A valid executable area
            // can still lack a frame or page-table storage under pressure.
            const auto *area = p.space.lookup(entry);
            return area && allows(area->access, Access::execute) ? Status::no_memory
                                                                 : Status::invalid;
        }
        return thread->install(entry, arg, storage) ? Status::ok : Status::no_memory;
    });
    if (status != Status::ok)
        return std::unexpected(status);
    if (p.life == Life::stopping)
        return std::unexpected(Status::cancelled);
    return thread;
}

// All fallible work is complete. Once posted, the first thread can
// start on another CPU before the creator returns to user space.
u64 commit(NewProcess &draft, NewThread &thread, TaskGuard &state) {
    auto &p = *draft;
    thread->affinity.allow_all(arch::cpu_count());
    p.life = Life::running;
    p.gate->local = p.readers.get();
    process_storage.publish(p);
    if (!p.initial())
        announce(p.birth, state);
    sched::Cpu::local().processes.credit();
    const auto id = p.id;
    draft.commit();
    start_thread(thread.release());
    return id;
}

void orphan(Process &parent, Process &child) {
    if (child.parent != &parent || !parent.child_count)
        panic("invalid child membership");
    parent.children.erase(child);
    --parent.child_count;
    child.parent = nullptr;
    child.waiter = nullptr;
    if (child.life == Life::zombie)
        withdraw(child);
}

i64 collect(Process &parent, Process &child) {
    const auto &event = child.death;
    const auto fault = event.status == Status::fault ? u64(event.message.op) + 1 : 0;
    const auto value = (fault << 32) | u32(event.message.args[0]);
    orphan(parent, child);
    return value;
}
} // namespace

ThreadCell *thread_cell(u32 slot) {
    return thread_storage.lookup(slot);
}

Process *find_process(Process &caller, u64 pid, TaskGuard &state) {
    auto *cell = process_storage.lookup(TaskId{pid}.index());
    if (!cell)
        return nullptr;
    state.acquire(Owner{caller}, Owner{*cell});
    auto *p = cell->object;
    return p && p->id == pid ? p : nullptr;
}

Thread *find_thread(Thread &self, u64 id) {
    if (!id)
        return &self;
    auto *cell = thread_cell(TaskId{id}.index());
    if (!cell || cell->owner.get() != self.process->gate)
        return nullptr;
    auto *t = cell->object;
    return t->id == id ? t : nullptr;
}

void retry_lifecycle() {
    auto &local = sched::Cpu::local();
    TaskGuard receiver;
    local.retry_events = !receiver.try_acquire(Owner{*root_task});
    if (receiver)
        pump(*root_task, receiver);
}

bool take_lifecycle(Event &event) {
    if (!lifecycle.count())
        pending.drain(lifecycle);
    auto *record = lifecycle.take();
    if (!record)
        return false;
    // FIFO delivery preserves fork before exit, even if both records
    // arrived before the initial task could run.
    auto &p = *record->subject;
    if (record == &p.birth) {
        event = {};
        event.kind = p.forked ? Kind::forked : Kind::started;
        event.source = p.id;
        event.message.args[0] = p.label;
    } else {
        event = p.death;
        release(p);
    }
    return true;
}

void bootstrap(const boot::Info &info) {
    clock_page.reset(vm::allocate());
    if (!clock_page)
        panic("cannot allocate clock page");
    const auto cpus = arch::cpu_count();
    Readers::initialize(cpus);
    Affinity::initialize(cpus);
    initialize_handles(cpus);
    initialize_ipc(cpus);
    configure_scheduler(*vm::direct<abi::Clock>(clock_page.get()));
    TaskGuard state;
    NewProcess draft(state);
    if (!draft)
        panic("root process allocation");
    auto &p = *draft;
    p.authority_kind = Process::Authority::initial;
    p.stack_size = 1 << 20;
    if (p.handles.prepare({~u32{}}) != Status::ok || !p.space.create(true))
        panic("root address space");
    trace::record(trace::Op::open, p.space.root(), 0);
    auto authority = p.root_authority();
    auto entry = load_root(p.space, info.root);
    if (!entry || !authority)
        panic("invalid root program");
    auto payload = p.space.expose(info.payload, vm::Use::immutable);
    if (!payload)
        panic("root payload");
    Initial initial{};
    initial.view = *payload;
    initial.view_bytes = info.payload.size;
    initial.authority = *authority;
    if (prepare_startup(p, initial) != Status::ok)
        panic("root startup record");
    auto thread = build_thread(p, *entry, p.startup, state);
    if (!thread)
        panic("root entry");
    root_task = &p;
    commit(draft, *thread, state);
    XC_LOG(Verbose, debugcon, "xCore: initial task ready");
}

Result<u64> launch(Process &creator, Handle authority, const Launch &spec, TaskGuard &state) {
    if (!spec.tasks.threads || !spec.stack_size || spec.stack_size % page_size ||
        spec.stack_size > vm::user_end - 4 * page_size || spec.context.count > max_context_bytes ||
        spec.budget > Budget::reserve)
        return std::unexpected(Status::invalid);
    const bool delegated = spec.on_behalf != ReplyToken{};
    auto required = Rights::launch;
    if (spec.budget == Budget::reserve)
        required = required | Rights::reserve;
    if (delegated) {
        if (!spec.on_behalf || spec.delegate != Rights::none)
            return std::unexpected(Status::invalid);
        required = required | Rights::launch_for;
    }
    if (!creator.authorized(authority, required))
        return std::unexpected(Status::denied);
    NewProcess draft(state);
    if (!draft)
        return std::unexpected(draft.error());
    auto &p = *draft;
    p.label = spec.label;
    p.stack_size = spec.stack_size;
    p.limits = spec.tasks;
    p.endpoint.mailbox.limit = spec.inbox;
    if (auto rc = p.handles.prepare({spec.handle_slots}); rc != Status::ok)
        return std::unexpected(rc);
    Initial initial{};
    initial.context_bytes = u32(spec.context.count);
    if (spec.delegate != Rights::none) {
        auto grant = p.delegate(creator, authority, spec.delegate);
        if (!grant)
            return std::unexpected(grant.error());
        initial.authority = *grant;
    }
    for (usize i = 0; i < grant_count; ++i) {
        if (!spec.grants[i].handle)
            continue;
        auto rc = p.inherit(creator, spec.grants[i], initial.handles[i]);
        if (rc != Status::ok)
            return std::unexpected(rc);
    }
    // The creator's VM lock pins its input addresses. Releasing process
    // control here lets other CPUs deliver IPC during construction.
    const auto rc = state.unlocked(Owner{creator}, [&] {
        if (!p.space.create(spec.budget == Budget::reserve))
            return Status::no_memory;
        trace::record(trace::Op::open, p.space.root(), p.label);
        auto status = construct(creator, p.space, spec, initial);
        if (status != Status::ok)
            return status;
        return prepare_startup(p, initial, &creator.space, spec.context.address);
    });
    if (rc != Status::ok)
        return std::unexpected(rc);
    auto thread = build_thread(p, spec.entry, p.startup, state);
    if (!thread)
        return std::unexpected(thread.error());
    Admission *consent = nullptr;
    if (delegated) {
        auto permit = launch_consent(creator, p, spec.on_behalf, state);
        if (!permit)
            return std::unexpected(permit.error());
        consent = *permit;
    } else {
        state.acquire(Owner{creator}, Owner{p});
    }
    if (creator.life != Life::running)
        return std::unexpected(Status::cancelled);
    if (!creator.authorized(authority, required))
        return std::unexpected(Status::denied);
    if (spec.listen) {
        auto *cap = creator.lookup(spec.listen, Object::port);
        if (!cap || !has(cap->rights, Rights::bind) || cap->port->anonymous)
            return std::unexpected(Status::denied);
        if (!cap->port->bind(p))
            return std::unexpected(Status::busy);
        p.endpoint.listener = cap->port;
    }
    // From here to publication there are no fallible steps or owner changes.
    p.subject = consent ? consent->subject() : creator.subject;
    if (consent)
        consent->consume();
    return commit(draft, *thread, state);
}

bool Thread::install_rings(u64 address) {
    auto &space = process->space;
    const auto cq = address + page_size;
    vm::Reservation rings(space, address);
    if (!rings.append(page_size, Access::read_write, vm::Use::ring) ||
        !rings.append(page_size, Access::read, vm::Use::ring))
        return false;
    const auto submissions = space.physical(address);
    const auto completions = space.physical(cq);
    if (!submissions || !completions ||
        !queue.install(vm::direct<Submissions>(submissions), vm::direct<Completions>(completions)))
        return false;
    rings.commit();
    queue_base = address;
    return true;
}

bool Thread::install(u64 entry, u64 arg, ThreadStorage storage) {
    auto &space = process->space;
    const auto base =
        space.find(storage.length + process->stack_size + 4 * page_size, storage.alignment);
    if (!base)
        return false;
    vm::Reservation span(space, base);
    if ((storage.length && !span.append(storage.length, Access::read_write, vm::Use::thread)) ||
        !span.append(page_size, Access::none, vm::Use::guard) ||
        !span.append(process->stack_size, Access::read_write, vm::Use::thread) ||
        !span.append(page_size, Access::none, vm::Use::guard) || !install_rings(span.cursor()))
        return false;
    span.commit();
    reservation_base = base;
    fpu.control = 0x37f;
    fpu.mxcsr = 0x1f80;
    frame.rip = entry;
    frame.rsp = queue_base - page_size - 8; // System V C++ function entry alignment
    frame.rdi = arg;
    frame.rsi = queue_base;
    frame.rdx = queue_base + page_size;
    frame.rcx = storage.length ? base : 0;
    frame.flags = 0x202;
    frame.cs = 35;
    frame.ss = 27;
    return true;
}

Result<u64> new_thread(Thread &caller, u64 entry, u64 arg, u64 mask, u64 word,
                       ThreadStorage storage, TaskGuard &state) {
    if (storage.length > vm::user_end || storage.length % page_size ||
        !vm::valid_alignment(storage.alignment))
        return std::unexpected(Status::invalid);
    const bool detached = word & abi::thread_detached;
    word &= ~abi::thread_detached;
    if (mask ? !Affinity::valid(arch::cpu_count(), word, mask) : word != 0)
        return std::unexpected(Status::invalid);
    auto thread = build_thread(*caller.process, entry, arg, state, storage);
    if (!thread)
        return std::unexpected(thread.error());
    if (mask)
        (*thread)->affinity.select(unsigned(word), mask);
    else
        (*thread)->affinity.inherit(caller.affinity);
    (*thread)->detached = detached;
    const auto id = (*thread)->id;
    start_thread(thread->release());
    return id;
}

Result<u64> fork_process(Thread &caller, const arch::Frame &frame, TaskGuard &state) {
    auto &parent = *caller.process;
    if (parent.authority_kind != Process::Authority::none ||
        (parent.endpoint.listener && !parent.endpoint.listener->anonymous) ||
        parent.devices.handles)
        return std::unexpected(Status::denied);
    if (parent.child_count >= parent.limits.children)
        return std::unexpected(Status::limit);
    auto &q = caller.queue;
    if (__atomic_load_n(&q.sq->release_address, __ATOMIC_RELAXED) || !q.refresh() || q.reserved ||
        q.cq->tail != q.consumed ||
        __atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE) != q.cq->submitted)
        return std::unexpected(Status::busy);
    NewProcess process(state);
    if (!process)
        return std::unexpected(process.error());
    auto &child = *process;
    auto reserved = reserve_thread(child);
    if (!reserved)
        return std::unexpected(reserved.error());
    auto t = std::move(*reserved);
    child.limits = parent.limits;
    child.endpoint.mailbox.limit = parent.endpoint.mailbox.limit;
    child.label = parent.label;
    child.forked = true;
    child.startup = parent.startup;
    child.stack_size = parent.stack_size;
    const bool cloned = state.unlocked(Owner{parent}, [&] {
        Initial start{};
        if (!parent.space.fetch(parent.startup, start))
            panic("missing process startup record");
        // The child inherits pointers and the calling stack. Its queue
        // contents and kernel reply credits always start empty.
        if (!child.space.create(false))
            return false;
        trace::record(trace::Op::open, child.space.root(), child.label);
        return parent.space.clone_into(child.space) &&
               prepare_startup(child, start, &parent.space, parent.startup + sizeof(Initial)) ==
                   Status::ok &&
               t->install_rings(caller.queue_base);
    });
    if (!cloned)
        return std::unexpected(Status::no_memory);
    state.acquire(Owner{parent}, Owner{child});
    if (parent.life != Life::running)
        return std::unexpected(Status::cancelled);
    if (auto status = child.inherit_handles(parent); status != Status::ok)
        return std::unexpected(status);
    t->reservation_base = caller.reservation_base;
    t->affinity.inherit(caller.affinity);
    caller.bases.save();
    t->bases = caller.bases;
    // The live parent still owns the hardware registers.
    t->fpu.save();
    t->frame = frame;
    t->frame.rax = 0;
    child.life = Life::running;
    child.subject = parent.subject;
    child.parent = &parent;
    parent.children.push(child);
    ++parent.child_count;
    child.gate->local = child.readers.get();
    process_storage.publish(child);
    announce(child.birth, state);
    sched::Cpu::local().processes.credit();
    sched::Cpu::local().forks.add();
    const auto id = child.id;
    start_thread(t.release());
    process.commit();
    return id;
}

i64 wait_process(Thread &caller, u64 pid, TaskGuard &state) {
    auto *child = find_process(*caller.process, pid, state);
    if (caller.process->life != Life::running)
        return result(Status::cancelled);
    if (!child || child->parent != caller.process)
        return result(Status::missing);
    if (child->life == Life::zombie)
        return collect(*caller.process, *child);
    if (child->waiter)
        return result(Status::busy);
    child->waiter = &caller;
    caller.waiting_for = child;
    caller.block(Phase::child);
    return 0;
}

void Thread::retire() {
    if (assigned || queue.reserved || phase.read().armed)
        panic("retiring a live thread");
    thread_cell(TaskId{id}.index())->owner.set(nullptr);
    process->members.erase(*this);
    --process->thread_count;
    sched::Cpu::local().threads.debit();
    thread_storage.withdraw(*this);
    thread_storage.release(*this);
}

void Thread::discard(TaskGuard &state) {
    // Join or detached exit consumes the public identity. An assignment
    // still pins the object across VM work and a concurrent stop.
    thread_cell(TaskId{id}.index())->owner.set(nullptr);
    phase = Phase::retiring;
    const auto size = queue_base + 2 * page_size - reservation_base;
    if (state.unlocked(Owner{*process}, [&] {
            return process->space.unmap(reservation_base, size, true);
        }) != Status::ok)
        panic("incomplete thread mapping");
    process->cancel_waits(reservation_base, size);
    if (!assigned)
        retire();
}

void end_thread(Thread &t, u64 value, i32 process_status, TaskGuard &state) {
    auto *owner = t.process;
    RetiredRegions retired;
    sched::release_on_exit(t, state);
    abandon(t, retired, state);
    if (retired)
        state.unlocked(Owner{*owner}, [&] { retired.drain(); });
    t.phase = Phase::exited;
    t.exit_value = value;
    if (t.joiner) {
        t.joiner->frame.rsi = value;
        t.joiner->unblock(0);
    }
    if (t.joiner || t.detached)
        t.discard(state);
    if (!--owner->live_threads)
        owner->stop(state, process_status);
}

void Process::stop(TaskGuard &state, i32 code, const arch::Frame *fault, u64 address) {
    state.acquire(Owner{*this});
    if (life != Life::running)
        return;
    if (initial()) {
        if (fault)
            XC_LOG(Fatal, debugcon, "initial task exception vector={:#x} ip={:#x} address={:#x}",
                   fault->vector, fault->rip, address);
        panic("initial task stopped");
    }
    life = Life::stopping;
    death = {};
    death.kind = Kind::exited;
    death.source = id;
    death.message.args[0] = u32(code);
    if (fault) {
        death.status = Status::fault;
        death.message.op = fault->vector;
        death.message.args[1] = fault->rip;
        death.message.args[2] = address;
        death.message.args[3] = fault->error;
    }
    // Admission is closed. Count assigned slots during the existing
    // cancellation walk. Each owner owes exactly one departure, even
    // if a thread is already inside the exit syscall.
    for (auto *member = members.first; member; member = member->member_links.next) {
        auto &t = *member;
        sched::WaitGuard guard(t);
        t.detach();
        if (t.assigned) {
            ++departures;
            if (t.phase == Phase::scheduled)
                reconsider(t);
        }
    }
    if (!departures)
        reclaim(state);
}

void Process::reset(TaskGuard &state, RetiredRegions &retired) {
    // Failed launches still own their unpublished reservation.
    endpoint.unbind(*this);
    LeaseReleases leases;
    retire_handles(retired, leases);
    state.unlocked(Owner{*this}, [&] {
        leases.drain();
        retired.drain();
        handles.reset();
        space.destroy();
    });
    if (!devices.idle())
        panic("retiring a device owner");
    if (waits.pending())
        panic("retiring a live word index");
    gate->local = nullptr;
    waits.reset();
    readers.reset();
    endpoint.reset();
}

void Process::reclaim(TaskGuard &state) {
    if (departures)
        panic("reclaim of active address space");
    // No assignment can enter this stopped root. A CPU may still be
    // polling for a return post after its last transfer. Revoke outside
    // process control before dropping the device lease or the page tree.
    if (space.residents().readers())
        state.unlocked(Owner{*this}, [&] { space.residents().revoke(); });
    RetiredRegions retired;
    disconnect(*this, retired, state);
    for (auto *t = members.first; t; t = t->member_links.next) {
        if (t->phase != Phase::exited)
            sched::release_on_exit(*t, state);
        abandon(*t, retired, state);
    }
    // A parent pins each child until this link is removed. Drop the
    // previous pair before looking at another child. A concurrent exit
    // can change the head while we wait, so always check the live link.
    const Owner self{*this};
    while (auto *child = children.first) {
        state.acquire(self, Owner{*child});
        if (children.first == child)
            orphan(*this, *child);
    }
    state.acquire(self);
    // The last dispatch still refers to its outgoing thread. Keep all
    // slots reserved until the private page tree has been destroyed.
    reset(state, retired);
    while (auto *thread = members.first)
        thread->retire();
    if (thread_count)
        panic("incomplete thread retirement");
    // The parent can orphan us while we wait. A link cannot be
    // replaced after birth. The remaining pointer is covered by both
    // gates, and only the parent gate touches the waiter's two links.
    if (parent)
        state.acquire(self, Owner{*parent});
    life = Life::zombie;
    sched::Cpu::local().processes.debit();
    if (!parent) {
        withdraw(*this);
    } else if (auto *joiner = waiter) {
        joiner->waiting_for = nullptr;
        const auto value = collect(*parent, *this);
        joiner->unblock(value);
    }
    announce(exit, state);
}
} // namespace kernel
