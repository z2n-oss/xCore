#include "trace.hpp"
#include "loader.hpp"

namespace kernel {
constinit Process processes[max_processes]{};
constinit Thread threads[max_threads]{};
Process *supervisor;
Statistics stats;

namespace {
u32 next_pid;
u32 next_tid;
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
    p.id = start.pid = ++next_pid;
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

i64 collect(Process &child) {
    child.parent_id = 0;
    if (!child.exit_pending)
        child.life = Life::unused;
    const auto &event = child.death;
    const auto fault = event.status == Status::fault ? u64(event.message.op) + 1 : 0;
    return (fault << 32) | u32(event.message.args[0]);
}

Thread *available_thread() {
    for (auto &thread : threads)
        if (thread.phase == Phase::unused)
            return &thread;
    return nullptr;
}
} // namespace

void bootstrap(const boot::Info &info) {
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
    for (auto &p : processes) {
        if (p.life != Life::unused)
            continue;
        auto status = prepare(p, parent, spec);
        if (!status)
            p.reset();
        return status;
    }
    return std::unexpected(Status::limit);
}

bool Thread::install_rings(u64 address) {
    auto &space = process->space;
    const auto cq = address + page_size;
    if (space.insert({address, cq, Access::read_write, Access::read_write, vm::Use::ring}) !=
        Status::ok)
        return false;
    if (space.insert({cq, cq + page_size, Access::read, Access::read, vm::Use::ring}) !=
        Status::ok) {
        space.unmap(address, page_size, true);
        return false;
    }
    const auto submissions = space.physical(address);
    const auto completions = space.physical(cq);
    if (!submissions || !completions) {
        space.unmap(address, 2 * page_size, true);
        return false;
    }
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
    auto cursor = stack_base;
    auto reserve = [&](u64 bytes, Access access, vm::Use use) {
        if (space.insert({cursor, cursor + bytes, access, access, use}) != Status::ok)
            return false;
        cursor += bytes;
        return true;
    };
    if (!reserve(page_size, Access::none, vm::Use::guard) ||
        !reserve(process->stack_size, Access::read_write, vm::Use::stack) ||
        !reserve(page_size, Access::none, vm::Use::guard) || !install_rings(cursor)) {
        if (cursor > stack_base)
            space.unmap(stack_base, cursor - stack_base, true);
        return false;
    }
    fpu.control = 0x37f;
    fpu.mxcsr = 0x1f80;
    frame.rip = entry;
    frame.rsp = cursor - page_size - 8; // System V C++ function entry alignment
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
    auto *t = available_thread();
    if (!t)
        return std::unexpected(Status::limit);
    *t = {};
    t->process = &p;
    t->id = ++next_tid;
    t->affinity = mask;
    if (!t->install(entry, arg)) {
        t->process = nullptr;
        return std::unexpected(Status::no_memory);
    }
    ++stats.threads;
    ++p.thread_count;
    make_ready(*t);
    return t->id;
}

Result<u32> fork_process(Thread &caller) {
    auto &parent = *caller.process;
    if (parent.supervisor || parent.listener || parent.devices)
        return std::unexpected(Status::denied);
    auto &q = caller.queue;
    if (!q.refresh() || q.reserved || q.cq->tail != q.consumed ||
        __atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE) != q.cq->submitted)
        return std::unexpected(Status::busy);
    auto *t = available_thread();
    if (!t)
        return std::unexpected(Status::limit);
    for (auto &child : processes) {
        if (child.life != Life::unused)
            continue;
        child.id = ++next_pid;
        child.image = parent.image;
        child.startup = parent.startup;
        child.stack_size = parent.stack_size;
        *t = {};
        t->process = &child;
        Startup start{};
        if (!parent.space.fetch(parent.startup, start))
            panic("missing process startup record");
        start.pid = child.id;
        // Keep user pointers, thread-local state and the calling stack valid.
        // Queue contents and kernel reply credits belong to the parent.
        if (child.space.create(false))
            trace::record(trace::Op::open, child.space.root(), child.image);
        if (!child.space.root() || !parent.space.clone_into(child.space) ||
            !publish(child, start) || !t->install_rings(caller.queue_base)) {
            t->process = nullptr;
            child.reset();
            return std::unexpected(Status::no_memory);
        }
        child.vacant = parent.vacant;
        for (usize i = 0; i < max_handles; ++i) {
            auto &cap = child.handles[i];
            cap = parent.handles[i];
            if (cap.kind == Object::none)
                continue;
            if (cap.kind == Object::region)
                cap.region->retain();
            else
                ++cap.port->refs;
            ++stats.handles;
        }
        t->id = ++next_tid;
        t->affinity = caller.affinity;
        t->stack_base = caller.stack_base;
        t->thread_pointer = caller.thread_pointer;
        t->fpu = caller.fpu;
        t->frame = caller.frame;
        t->frame.rax = 0;
        child.life = Life::running;
        child.parent_id = parent.id;
        child.birth_pending = true;
        child.thread_count = 1;
        ++stats.processes;
        ++stats.threads;
        ++stats.forks;
        make_ready(*t);
        pump(*supervisor);
        return child.id;
    }
    return std::unexpected(Status::limit);
}

i64 wait_process(Thread &caller, u64 pid) {
    for (auto &child : processes) {
        if (child.life == Life::unused || child.parent_id != caller.process->id || child.id != pid)
            continue;
        if (child.life == Life::zombie)
            return collect(child);
        for (auto &thread : threads)
            if (thread.phase == Phase::child && thread.wait_pid == pid)
                return result(Status::busy);
        caller.wait_pid = pid;
        caller.block(Phase::child);
        return 0;
    }
    return result(Status::missing);
}

void Process::cancel_waits(u64 base, u64 bytes) {
    for (auto &t : threads)
        if (t.phase == Phase::word && t.process == this && t.word_va >= base &&
            t.word_va - base < bytes)
            t.unblock(result(Status::cancelled));
}

void Thread::discard() {
    const auto size = process->stack_size + 4 * page_size;
    process->cancel_waits(stack_base, size);
    if (process->space.unmap(stack_base, size, true) != Status::ok)
        panic("incomplete thread mapping");
    --process->thread_count;
    --stats.threads;
    phase = Phase::unused;
    process = nullptr;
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
    for (auto &peer : threads)
        if (peer.process == owner && peer.phase != Phase::exited)
            return;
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
    for (auto &t : threads)
        if (t.process == this && t.phase == Phase::executing && t.cpu != arch::cpu())
            reschedule(t.cpu);
    if (!executing)
        reclaim();
}

void Process::reset() {
    for (auto &cap : handles)
        cap.clear(*this, &cap - handles);
    space.destroy();
    head = tail = executing = thread_count = 0;
    startup = stack_size = 0;
    parent_id = 0;
    birth_pending = exit_pending = false;
    interrupts = 0;
    notifications = 0;
    supervisor = false;
    listener = nullptr;
    life = Life::unused;
}

void Process::reclaim() {
    if (executing)
        panic("reclaim of active address space");
    disconnect(*this);
    for (auto &t : threads) {
        if (t.process != this)
            continue;
        abandon(t);
        t.phase = Phase::unused;
        t.process = nullptr;
        --stats.threads;
    }
    for (auto &child : processes) {
        if (child.parent_id != id)
            continue;
        child.parent_id = 0;
        if (child.life == Life::zombie && !child.exit_pending)
            child.life = Life::unused;
    }
    const auto parent = parent_id;
    const auto announce = birth_pending;
    reset();
    parent_id = parent;
    birth_pending = announce;
    life = Life::zombie;
    exit_pending = true;
    --stats.processes;
    if (parent_id) {
        for (auto &thread : threads) {
            if (thread.phase == Phase::child && thread.wait_pid == id &&
                thread.process->id == parent_id) {
                thread.unblock(collect(*this));
                break;
            }
        }
    }
    pump(*kernel::supervisor);
}
} // namespace kernel
