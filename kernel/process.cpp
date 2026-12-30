#include "trace.hpp"
#include "loader.hpp"

namespace kernel {
// Boot-lifetime storage. Reaping a process resets its space immediately.
// There is no hosted exit registry at kernel shutdown.
[[clang::no_destroy]] constinit Process processes[max_processes]{};
constinit Thread threads[max_threads]{};
Process *supervisor;
Statistics stats;

namespace {
Slots<max_processes> free_processes;
Slots<max_threads> free_threads;
Slots<max_processes, false> births, deaths;
const boot::Archive *images;
boot::Range volume;

bool publish(Process &process, const Startup &start) {
    auto &space = process.space;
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

Result<u32> prepare(Process &p, Process *parent, const Launch &spec) {
    Startup start{};
    start.pid = p.id;
    p.image = start.image = spec.image;
    memcpy(start.args, spec.args, sizeof(start.args));
    p.supervisor = !parent;
    if (!parent)
        start.authority = p.authority();
    else if (spec.archive && !parent->authorized(spec.archive, Rights::boot_files))
        return std::unexpected(Status::denied);
    if (!p.space.create(p.supervisor || spec.listen || spec.archive))
        return std::unexpected(Status::no_memory);
    trace::record(trace::Op::open, p.space.root(), p.image);
    const auto entry = load_program(p, volume, !parent || spec.archive, start);
    if (!entry)
        return std::unexpected(entry.error());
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
            if (cap->port->server)
                return std::unexpected(Status::busy);
            p.listener = cap->port;
        }
    }
    if (!publish(p, start))
        return std::unexpected(Status::no_memory);
    p.life = Life::running;
    const auto tid = new_thread(p, *entry, p.startup, (1ull << arch::cpu_count()) - 1);
    if (!tid)
        return tid;
    if (p.listener)
        p.listener->server = &p;
    if (p.supervisor)
        supervisor = &p;
    ++stats.processes;
    return p.id;
}

// IDs encode the slot and its generation. A slot whose next ID would wrap
// is retired, so a delayed operation can never select a newer occupant.
void recycle(Process &p) {
    p.life = Life::unused;
    if (p.id <= ~u32{} - max_processes && !free_processes.give(&p - processes))
        panic("process slot already free");
}

void rollback(Process *p) {
    p->reset();
    recycle(*p);
}

using NewProcess = UniqueResource<Process *, rollback>;

NewProcess reserve_process() {
    const auto slot = free_processes.take();
    if (slot == max_processes)
        return {};
    auto &p = processes[slot];
    p.life = Life::constructing;
    p.id = p.id ? p.id + max_processes : slot + 1;
    return NewProcess{&p};
}

void recycle_thread(Thread *thread) {
    thread->phase = Phase::unused;
    thread->process = nullptr;
    if (thread->id <= ~u32{} - max_threads && !free_threads.give(thread - threads))
        panic("thread slot already free");
}

using NewThread = UniqueResource<Thread *, recycle_thread>;

NewThread reserve_thread(Process &p) {
    const auto slot = free_threads.take();
    if (slot == max_threads)
        return {};
    auto &t = threads[slot];
    const auto id = t.id ? t.id + max_threads : slot + 1;
    t = {};
    t.id = id;
    t.process = &p;
    return NewThread{&t};
}

void start_thread(Thread *thread) {
    auto &p = *thread->process;
    p.members.give(thread - threads);
    ++p.thread_count;
    ++p.live_threads;
    ++stats.threads;
    make_ready(*thread);
}

void orphan(Process &child) {
    const auto slot = &child - processes;
    child.parent->children.erase(slot);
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

Process *find_process(u64 pid) {
    if (!pid || pid > ~u32{})
        return nullptr;
    auto &p = processes[(pid - 1) % max_processes];
    return p.life != Life::unused && p.life != Life::constructing && p.id == pid ? &p : nullptr;
}

Thread *find_thread(Thread &self, u64 id) {
    if (!id)
        return &self;
    auto &t = threads[(id - 1) % max_threads];
    return t.phase != Phase::unused && t.id == id && t.process == self.process ? &t : nullptr;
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
    configure_scheduler();
    volume = info.archive;
    images = vm::direct<boot::Archive>(volume.start);
    if (!images->valid(volume.size))
        panic("invalid boot archive");
    for (u32 i = 0; i < images->count; ++i) {
        if (memcmp(images->entries[i].name, info.init, sizeof(info.init)))
            continue;
        Launch spec{};
        spec.image = i;
        if (!launch(nullptr, spec))
            panic("cannot launch initial task");
        log("xCore: initial task ");
        log(info.init);
        log("\n");
        return;
    }
    panic("initial image missing");
}

Result<u32> launch(Process *parent, const Launch &spec) {
    if (parent && !parent->supervisor)
        return std::unexpected(Status::denied);
    if (spec.image >= images->count || spec.args[max_args - 1])
        return std::unexpected(Status::invalid);
    auto p = reserve_process();
    if (!p)
        return std::unexpected(Status::limit);
    auto status = prepare(*p, parent, spec);
    if (status)
        (void)p.release();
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
    if (!submissions || !completions)
        return false;
    rings.commit();
    queue_base = address;
    queue.sq = vm::direct<Submissions>(submissions);
    queue.cq = vm::direct<Completions>(completions);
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

Result<u32> new_thread(Process &p, u64 entry, u64 arg, u64 mask) {
    if (p.thread_count >= threads_per_process)
        return std::unexpected(Status::limit);
    if (!mask || mask >> arch::cpu_count() || !p.space.physical(entry, Access::execute))
        return std::unexpected(Status::invalid);
    auto thread = reserve_thread(p);
    if (!thread)
        return std::unexpected(Status::limit);
    thread->affinity = mask;
    if (!thread->install(entry, arg))
        return std::unexpected(Status::no_memory);
    const auto id = thread->id;
    start_thread(thread.release());
    return id;
}

Result<u32> fork_process(Thread &caller, const arch::Frame &frame) {
    auto &parent = *caller.process;
    if (parent.supervisor || parent.listener || parent.devices)
        return std::unexpected(Status::denied);
    auto &q = caller.queue;
    if (!q.refresh() || q.reserved || q.cq->tail != q.consumed ||
        __atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE) != q.cq->submitted)
        return std::unexpected(Status::busy);
    auto process = reserve_process();
    if (!process)
        return std::unexpected(Status::limit);
    auto &child = *process;
    auto t = reserve_thread(child);
    if (!t)
        return std::unexpected(Status::limit);
    child.image = parent.image;
    child.startup = parent.startup;
    child.stack_size = parent.stack_size;
    Startup start{};
    if (!parent.space.fetch(parent.startup, start))
        panic("missing process startup record");
    start.pid = child.id;
    // Keep user pointers, thread-local state and the calling stack valid.
    // Queue contents and kernel reply credits belong to the parent.
    if (child.space.create(false))
        trace::record(trace::Op::open, child.space.root(), child.image);
    if (!child.space.root() || !parent.space.clone_into(child.space) || !publish(child, start) ||
        !t->install_rings(caller.queue_base))
        return std::unexpected(Status::no_memory);
    child.vacant = parent.vacant;
    // Inherit stale generations as well as live capabilities.
    memcpy(child.handles, parent.handles, sizeof(child.handles));
    child.vacant.allocated([&](unsigned i) {
        auto &cap = child.handles[i];
        if (cap.kind == Object::none)
            return;
        if (cap.kind == Object::region)
            cap.region->retain();
        else
            ++cap.port->refs;
        ++stats.handles;
    });
    t->affinity = caller.affinity;
    t->stack_base = caller.stack_base;
    t->thread_pointer = caller.thread_pointer;
    // The live parent still owns the hardware registers.
    t->fpu.save();
    t->frame = frame;
    t->frame.rax = 0;
    child.life = Life::running;
    child.parent = &parent;
    const auto slot = &child - processes;
    parent.children.give(slot);
    births.give(slot);
    ++stats.processes;
    ++stats.forks;
    start_thread(t.release());
    (void)process.release();
    pump(*supervisor);
    return child.id;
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
    word_waits.each([&](unsigned slot) {
        auto &t = threads[slot];
        if (t.word_va >= base && t.word_va - base < bytes)
            t.unblock(result(Status::cancelled));
    });
}

void Thread::discard() {
    const auto size = process->stack_size + 4 * page_size;
    process->cancel_waits(stack_base, size);
    if (process->space.unmap(stack_base, size, true) != Status::ok)
        panic("incomplete thread mapping");
    --process->thread_count;
    --stats.threads;
    process->members.erase(this - threads);
    recycle_thread(this);
}

void end_thread(Thread &t, i32 status) {
    auto *owner = t.process;
    abandon(t);
    t.phase = Phase::exited;
    t.exit_status = status;
    if (t.joiner) {
        t.joiner->unblock(u32(status));
        t.discard();
    }
    if (!--owner->live_threads)
        owner->stop(status);
}

void Process::stop(i32 code, const arch::Frame *fault, u64 address) {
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
    members.each([&](unsigned slot) {
        auto &t = threads[slot];
        t.detach();
        if (t.phase == Phase::executing && t.cpu != arch::cpu())
            reschedule(t.cpu);
    });
    if (!executing)
        reclaim();
}

void Process::reset() {
    vacant.allocated([&](unsigned slot) { handles[slot].clear(*this, slot); });
    space.destroy();
    executing = thread_count = live_threads = 0;
    startup = stack_size = 0;
    interrupts = 0;
    notifications = 0;
    supervisor = false;
    listener = nullptr;
}

void Process::reclaim() {
    if (executing)
        panic("reclaim of active address space");
    disconnect(*this);
    members.each([&](unsigned slot) {
        auto &t = threads[slot];
        abandon(t);
        members.erase(slot);
        recycle_thread(&t);
        --stats.threads;
    });
    children.each([](unsigned slot) { orphan(processes[slot]); });
    reset();
    life = Life::zombie;
    deaths.give(this - processes);
    --stats.processes;
    if (auto *joiner = waiter)
        joiner->unblock(collect(*this));
    pump(*kernel::supervisor);
}
} // namespace kernel
