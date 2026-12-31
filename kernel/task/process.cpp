#include "process.hpp"
#include "thread.hpp"
#include "storage.hpp"
#include "syscall.hpp"
#include "diag/stats.hpp"
#include "ipc/port.hpp"
#include "ipc/route.hpp"
#include "sched/scheduler.hpp"
#include "sched/words.hpp"
#include <xc/boot/archive.hpp>
#include <xc/memory.hpp>
#include "diag/trace.hpp"
#include "loader.hpp"

namespace kernel {
using namespace xc::abi;
// Boot-lifetime storage. Reaping a process resets its space immediately.
// There is no hosted exit registry at kernel shutdown.
[[clang::no_destroy]] constinit Process processes[max_processes]{};

Process *supervisor;
Statistics stats;

namespace {
constinit vm::MetadataPool<WordWaits>::LocalPool word_indexes;
Slots<max_processes> free_processes;
[[clang::no_destroy]] constinit TaskStorage<Thread, ThreadCell> thread_storage;
Slots<max_processes, false> births, deaths;
const boot::Archive *images;
boot::Range volume;
[[clang::no_destroy]] constinit vm::OwnedFrame clock_page;

bool publish(Process &process, Startup &start) {
    start.fsgsbase = arch::fsgsbase;
    auto &space = process.space;
    if (!start.clock_address) {
        auto address = space.expose({clock_page.get(), page_size});
        if (!address)
            return false;
        start.clock_address = *address;
    }
    // The fork path inherits the mapping at its original virtual address.
    if (space.physical(start.clock_address) != clock_page.get())
        return false;
    if (!process.startup)
        process.startup = space.find(page_size);
    auto base = process.startup;
    if (!base || space.insert({base, base + page_size, Access::read, Access::read,
                               vm::Use::startup}) != Status::ok)
        return false;
    auto pa = space.physical(base);
    if (!pa)
        return false;
    memcpy(vm::direct(pa), &start, sizeof(start));
    return true;
}

// IDs encode the slot and its generation. A slot whose next ID would wrap
// is retired, so a delayed operation can never select a newer occupant.
void recycle(Process &p) {
    p.life = Life::unused;
    if (TaskId{p.id}.reusable() && !free_processes.give(&p - processes))
        panic("process slot already free");
}

// The scheduler protects the slot. The draft owns its unpublished
// resources and can unwind a partial address space outside that lock.
class NewProcess {
    TaskGuard &state_;
    Process *slot_{};

  public:
    explicit NewProcess(TaskGuard &state) : state_(state) {
        const auto slot = free_processes.take();
        if (slot == max_processes)
            return;
        slot_ = &processes[slot];
        slot_->life = Life::constructing;
        slot_->id = TaskId{slot_->id}.next(slot);
    }

    NewProcess(const NewProcess &) = delete;
    NewProcess &operator=(const NewProcess &) = delete;

    ~NewProcess() {
        if (slot_) {
            RetiredRegions retired;
            slot_->reset(state_, retired);
            recycle(*slot_);
        }
    }

    explicit operator bool() const { return slot_ != nullptr; }

    Process &operator*() const { return *slot_; }

    void commit() noexcept { slot_ = nullptr; }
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
    return NewThread{thread};
}

void start_thread(Thread *thread) {
    auto &p = *thread->process;
    thread->queue.cq->thread = {thread->id, 0, thread->affinity};
    p.members.push(*thread);
    thread_cell(TaskId{thread->id}.index())->owner.set(&p);
    ++p.thread_count;
    ++p.live_threads;
    ++stats.threads;
    make_ready(*thread);
}

Result<NewThread> build_thread(Process &p, u64 entry, u64 arg, u64 mask, TaskGuard &state) {
    if (p.thread_count >= p.limits.threads)
        return std::unexpected(Status::limit);
    if (!mask || mask >> arch::cpu_count())
        return std::unexpected(Status::invalid);
    auto reserved = reserve_thread(p);
    if (!reserved)
        return std::unexpected(reserved.error());
    auto thread = std::move(*reserved);
    // Phase::unused hides the slot from lookup. Other threads can still
    // stop this process while we construct the stack and queue pair.
    const auto status = state.unlocked(Owner{p}, [&] {
        if (!p.space.physical(entry, Access::execute))
            return Status::invalid;
        thread->affinity = mask;
        return thread->install(entry, arg) ? Status::ok : Status::no_memory;
    });
    if (status != Status::ok)
        return std::unexpected(status);
    if (p.life == Life::stopping)
        return std::unexpected(Status::cancelled);
    return thread;
}

Result<u64> prepare(Process &p, Process *parent, const Launch &spec, TaskGuard &state) {
    Startup start{};
    start.pid = p.id;
    p.image = start.image = spec.image;
    memcpy(start.args, spec.args, sizeof(start.args));
    p.supervisor = !parent;
    p.word_waits = word_indexes.take();
    if (!p.word_waits)
        return std::unexpected(Status::no_memory);
    p.limits = spec.tasks;
    p.endpoint.mailbox.limit = spec.inbox;
    if (auto status = p.handles.prepare({spec.handle_slots}); status != Status::ok)
        return std::unexpected(status);
    if (!parent) {
        auto authority = p.authority();
        if (!authority)
            return std::unexpected(authority.error());
        start.authority = *authority;
    } else if (spec.archive && !parent->authorized(spec.archive, Rights::boot_files))
        return std::unexpected(Status::denied);
    if (parent) {
        for (usize i = 0; i < grant_count; ++i) {
            if (!spec.grants[i].handle)
                continue;
            auto status = p.inherit(*parent, spec.grants[i], start.handles[i]);
            if (status != Status::ok)
                return std::unexpected(status);
        }
        if (spec.listen) {
            auto *cap = parent->lookup(spec.listen, Object::port);
            if (!cap || !has(cap->rights, Rights::bind))
                return std::unexpected(Status::denied);
            if (!cap->port->bind(p))
                return std::unexpected(Status::busy);
            p.endpoint.listener = cap->port;
        }
    }
    // This slot remains invisible to process lookup until every mapping
    // and the initial thread are ready. The child already owns its grants.
    const auto entry = state.unlocked(Owner{p}, [&]() -> Result<u64> {
        if (!p.space.create(p.supervisor || spec.listen || spec.archive))
            return std::unexpected(Status::no_memory);
        trace::record(trace::Op::open, p.space.root(), p.image);
        auto address = load_program(p, volume, !parent || spec.archive, start);
        if (address && !publish(p, start))
            return std::unexpected(Status::no_memory);
        return address;
    });
    if (!entry)
        return std::unexpected(entry.error());
    auto thread = build_thread(p, *entry, p.startup, (1ull << arch::cpu_count()) - 1, state);
    if (!thread)
        return std::unexpected(thread.error());
    state.cover(Owner{p});
    p.life = Life::running;
    if (p.supervisor)
        supervisor = &p;
    ++stats.processes;
    // Publishing a runnable slot lets a remote CPU execute immediately.
    // Finish the process and bind the listener before posting its first slot.
    const auto id = p.id;
    start_thread(thread->release());
    return id;
}

void orphan(Process &child) {
    const auto slot = &child - processes;
    child.parent->children.erase(slot);
    --child.parent->child_count;
    child.parent = nullptr;
    child.waiter = nullptr;
    if (child.life == Life::zombie && !deaths.contains(slot))
        recycle(child);
}

i64 collect(Process &child) {
    const auto &event = child.death;
    const auto fault = event.status == Status::fault ? u64(event.message.op) + 1 : 0;
    const auto value = (fault << 32) | u32(event.message.args[0]);
    orphan(child);
    return value;
}
} // namespace

ThreadCell *thread_cell(u32 slot) {
    return thread_storage.lookup(slot);
}

Process *find_process(u64 pid) {
    const auto slot = TaskId{pid}.index();
    if (slot >= max_processes)
        return nullptr;
    auto &p = processes[slot];
    return p.life != Life::unused && p.life != Life::constructing && p.id == pid ? &p : nullptr;
}

Thread *find_thread(Thread &self, u64 id) {
    if (!id)
        return &self;
    auto *cell = thread_cell(TaskId{id}.index());
    if (!cell || cell->owner.get() != self.process)
        return nullptr;
    auto *t = cell->object;
    return t->id == id ? t : nullptr;
}

bool take_lifecycle(Event &event) {
    const auto born = births.first();
    const auto exited = deaths.first();
    if (born == max_processes && exited == max_processes)
        return false;
    // A short-lived child may exit before init can read its birth record.
    if (born <= exited) {
        births.erase(born);
        auto &p = processes[born];
        event = {};
        event.kind = Kind::forked;
        event.source = p.id;
        event.message.args[0] = p.image;
    } else {
        deaths.erase(exited);
        auto &p = processes[exited];
        event = p.death;
        if (!p.parent)
            recycle(p);
    }
    return true;
}

void bootstrap(const boot::Info &info) {
    clock_page.reset(vm::allocate());
    if (!clock_page)
        panic("cannot allocate clock page");
    configure_scheduler(*vm::direct<abi::Clock>(clock_page.get()));
    volume = info.archive;
    images = vm::direct<boot::Archive>(volume.start);
    if (!images->valid(volume.size))
        panic("invalid boot archive");
    for (u32 i = 0; i < images->count; ++i) {
        if (memcmp(images->entries[i].name, info.init, sizeof(info.init)))
            continue;
        Launch spec{};
        spec.image = i;
        TaskGuard state(scheduler_lock, Owner{});
        if (!launch(nullptr, spec, state))
            panic("cannot launch initial task");
        log("xCore: initial task ");
        log(info.init);
        log("\n");
        return;
    }
    panic("initial image missing");
}

Result<u64> launch(Process *parent, const Launch &spec, TaskGuard &state) {
    if (parent && !parent->supervisor)
        return std::unexpected(Status::denied);
    if (!spec.tasks.threads || spec.image >= images->count || spec.args[max_args - 1])
        return std::unexpected(Status::invalid);
    NewProcess p(state);
    if (!p)
        return std::unexpected(Status::limit);
    auto status = prepare(*p, parent, spec, state);
    if (status)
        p.commit();
    return status;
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

bool Thread::install(u64 entry, u64 arg) {
    auto &space = process->space;
    stack_base = space.find(process->stack_size + 4 * page_size);
    if (!stack_base)
        return false;
    vm::Reservation stack(space, stack_base);
    if (!stack.append(page_size, Access::none, vm::Use::guard) ||
        !stack.append(process->stack_size, Access::read_write, vm::Use::stack) ||
        !stack.append(page_size, Access::none, vm::Use::guard) || !install_rings(stack.cursor()))
        return false;
    stack.commit();
    fpu.control = 0x37f;
    fpu.mxcsr = 0x1f80;
    frame.rip = entry;
    frame.rsp = stack.cursor() - page_size - 8; // System V C++ function entry alignment
    frame.rdi = arg;
    frame.rsi = queue_base;
    frame.rdx = queue_base + page_size;
    frame.flags = 0x202;
    frame.cs = 35;
    frame.ss = 27;
    return true;
}

Result<u64> new_thread(Process &p, u64 entry, u64 arg, u64 mask, TaskGuard &state) {
    auto thread = build_thread(p, entry, arg, mask, state);
    if (!thread)
        return std::unexpected(thread.error());
    const auto id = (*thread)->id;
    start_thread(thread->release());
    return id;
}

Result<u64> fork_process(Thread &caller, const arch::Frame &frame, TaskGuard &state) {
    auto &parent = *caller.process;
    if (parent.supervisor || (parent.endpoint.listener && !parent.endpoint.listener->anonymous) ||
        parent.devices.handles)
        return std::unexpected(Status::denied);
    if (parent.child_count >= parent.limits.children)
        return std::unexpected(Status::limit);
    auto &q = caller.queue;
    if (!q.refresh() || q.reserved || q.cq->tail != q.consumed ||
        __atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE) != q.cq->submitted)
        return std::unexpected(Status::busy);
    NewProcess process(state);
    if (!process)
        return std::unexpected(Status::limit);
    auto &child = *process;
    child.word_waits = word_indexes.take();
    if (!child.word_waits)
        return std::unexpected(Status::no_memory);
    auto reserved = reserve_thread(child);
    if (!reserved)
        return std::unexpected(reserved.error());
    auto t = std::move(*reserved);
    child.limits = parent.limits;
    child.endpoint.mailbox.limit = parent.endpoint.mailbox.limit;
    child.image = parent.image;
    child.startup = parent.startup;
    child.stack_size = parent.stack_size;
    const bool cloned = state.unlocked(Owner{parent}, [&] {
        Startup start{};
        if (!parent.space.fetch(parent.startup, start))
            panic("missing process startup record");
        start.pid = child.id;
        // The child inherits pointers and the calling stack. Its queue
        // contents and kernel reply credits always start empty.
        if (!child.space.create(false))
            return false;
        trace::record(trace::Op::open, child.space.root(), child.image);
        return parent.space.clone_into(child.space) && publish(child, start) &&
               t->install_rings(caller.queue_base);
    });
    if (!cloned)
        return std::unexpected(Status::no_memory);
    if (parent.life != Life::running)
        return std::unexpected(Status::cancelled);
    if (auto status = child.inherit_handles(parent); status != Status::ok)
        return std::unexpected(status);
    t->affinity = caller.affinity;
    t->stack_base = caller.stack_base;
    caller.bases.save();
    t->bases = caller.bases;
    // The live parent still owns the hardware registers.
    t->fpu.save();
    t->frame = frame;
    t->frame.rax = 0;
    state.cover(Owner{child});
    child.life = Life::running;
    child.parent = &parent;
    const auto slot = &child - processes;
    parent.children.give(slot);
    ++parent.child_count;
    births.give(slot);
    ++stats.processes;
    ++stats.forks;
    const auto id = child.id;
    start_thread(t.release());
    process.commit();
    pump(*supervisor, state);
    return id;
}

i64 wait_process(Thread &caller, u64 pid) {
    auto *child = find_process(pid);
    if (!child || child->parent != caller.process)
        return result(Status::missing);
    if (child->life == Life::zombie)
        return collect(*child);
    if (child->waiter)
        return result(Status::busy);
    child->waiter = &caller;
    caller.waiting_for = child;
    caller.block(Phase::child);
    return 0;
}

void Process::cancel_waits(u64 base, u64 bytes) {
    word_waits->each([&](Thread &t) {
        if (t.word_va >= base && t.word_va - base < bytes) {
            auto links = sched::lock_wait(t.phase.read());
            t.unblock(result(Status::cancelled));
        }
    });
}

void Thread::retire() {
    if (assigned || queue.reserved || phase.read().owner != arch::max_cpus)
        panic("retiring a live thread");
    thread_cell(TaskId{id}.index())->owner.set(nullptr);
    process->members.erase(*this);
    --process->thread_count;
    --stats.threads;
    thread_storage.release(*this);
}

void Thread::discard(TaskGuard &state) {
    // A join consumes the public identity. The current assignment
    // still pins the object across VM work and a concurrent stop.
    thread_cell(TaskId{id}.index())->owner.set(nullptr);
    phase = Phase::retiring;
    const auto size = process->stack_size + 4 * page_size;
    if (state.unlocked(Owner{*process},
                       [&] { return process->space.unmap(stack_base, size, true); }) != Status::ok)
        panic("incomplete thread mapping");
    process->cancel_waits(stack_base, size);
    if (!assigned)
        retire();
}

void end_thread(Thread &t, i32 status, TaskGuard &state) {
    auto *owner = t.process;
    RetiredRegions retired;
    abandon(t, retired, state);
    if (retired)
        state.unlocked(Owner{*owner}, [&] { retired.drain(); });
    t.phase = Phase::exited;
    t.exit_status = status;
    if (t.joiner) {
        t.joiner->unblock(u32(status));
        t.discard(state);
    }
    if (!--owner->live_threads)
        owner->stop(state, status);
}

void Process::stop(TaskGuard &state, i32 code, const arch::Frame *fault, u64 address) {
    state.cover(Owner{*this});
    if (life != Life::running)
        return;
    if (supervisor) {
        if (fault) {
            log("supervisor exception vector=");
            hex(fault->vector);
            log(" ip=");
            hex(fault->rip);
            log(" address=");
            hex(address);
        }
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
        auto links = sched::lock_wait(t.phase.read());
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
    handles.allocated([&](unsigned slot) { handles[slot].clear(*this, slot, retired); });
    state.unlocked(Owner{*this}, [&] {
        retired.drain();
        handles.reset();
        space.destroy();
    });
    departures = live_threads = 0;
    startup = stack_size = 0;
    if (!devices.idle())
        panic("retiring a device owner");
    if (word_waits && word_waits->pending())
        panic("retiring a live word index");
    word_waits.reset();
    endpoint.reset();
    supervisor = false;
}

void Process::reclaim(TaskGuard &state) {
    if (departures)
        panic("reclaim of active address space");
    // No assignment can enter this stopped root. A CPU may still be
    // polling for a return post after its last transfer. Revoke outside
    // scheduler state before dropping the device lease or the page tree.
    if (space.residents().readers())
        state.unlocked(Owner{*this}, [&] { space.residents().revoke(); });
    RetiredRegions retired;
    disconnect(*this, retired, state);
    for (auto *t = members.first; t; t = t->member_links.next)
        abandon(*t, retired, state);
    children.each([](unsigned slot) { orphan(processes[slot]); });
    // The last dispatch still refers to its outgoing thread. Keep all
    // slots reserved until the private page tree has been destroyed.
    reset(state, retired);
    while (auto *thread = members.first)
        thread->retire();
    if (thread_count)
        panic("incomplete thread retirement");
    life = Life::zombie;
    deaths.give(this - processes);
    --stats.processes;
    if (auto *joiner = waiter) {
        state.cover(Owner{*joiner->process});
        joiner->unblock(collect(*this));
    }
    pump(*kernel::supervisor, state);
}
} // namespace kernel
