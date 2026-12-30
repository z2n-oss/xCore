#include "core.hpp"

namespace kernel {
constinit Process processes[max_processes]{};
constinit Thread threads[max_threads]{};
Process *supervisor;
Process *serial_driver;
Statistics stats;

namespace {
u32 next_pid;
u32 next_tid;
const boot::Archive *images;
boot::Range volume;

void cancel_word_waits(Process &process, u64 base, usize bytes) {
    for (auto &t : threads)
        if (t.phase == Phase::word && t.process == &process && t.word_va >= base &&
            t.word_va - base < bytes)
            t.unblock(result(Status::cancelled));
}

i64 prepare(Process &p, Process *parent, const Launch &spec, const elf::Image &image) {
    Startup start{};
    start.pid = ++next_pid;
    start.image = spec.image;
    memcpy(start.args, spec.args, sizeof(start.args));
    if (!p.space.create() || !p.space.load(image) || !p.space.fresh(vm::startup, 1, vm::read))
        return result(Status::no_memory);
    p.id = start.pid;
    p.supervisor = !parent;
    p.serial = spec.privilege == Privilege::serial;
    if (p.serial && serial_driver)
        return result(Status::busy);
    if (!parent || spec.privilege == Privilege::archive) {
        for (usize i = 0; i < volume.size; i += page_size)
            if (!p.space.map(vm::archive_base + i, volume.start + i, vm::read))
                return result(Status::no_memory);
        start.archive = vm::archive_base;
        start.archive_bytes = volume.size;
    }
    if (parent) {
        for (usize i = 0; i < grant_count; ++i) {
            if (!spec.grants[i].handle)
                continue;
            auto status = p.inherit(*parent, spec.grants[i], start.handles[i]);
            if (status != Status::ok)
                return result(status);
        }
        if (spec.listen) {
            auto *cap = parent->lookup(spec.listen, Object::port);
            if (!cap)
                return result(Status::denied);
            if (cap->port->server)
                return result(Status::busy);
            p.listener = cap->port;
        }
    }
    memcpy(vm::direct(p.space.physical(vm::startup)), &start, sizeof(start));
    p.life = Life::running;
    const auto tid = new_thread(p, image.entry(), vm::startup, (1ull << arch::cpu_count()) - 1);
    if (tid < 0)
        return tid;
    if (p.listener)
        p.listener->server = &p;
    if (p.serial)
        serial_driver = &p;
    if (p.supervisor)
        supervisor = &p;
    ++stats.processes;
    return p.id;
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
        if (launch(nullptr, spec) < 0)
            panic("cannot launch initial task");
        log("xCore: initial task ");
        log(info.init);
        log("\n");
        return;
    }
    panic("initial image missing");
}

i64 launch(Process *parent, const Launch &spec) {
    if (parent && !parent->supervisor)
        return result(Status::denied);
    if (spec.image >= images->count || spec.args[max_args - 1] ||
        spec.privilege > Privilege::archive)
        return result(Status::invalid);
    elf::Image image;
    if (!image.parse(images->file(spec.image), vm::user_min, vm::image_end))
        return result(Status::bad_image);
    for (auto &p : processes) {
        if (p.life != Life::unused)
            continue;
        auto status = prepare(p, parent, spec, image);
        if (status < 0)
            p.reset();
        return status;
    }
    return result(Status::limit);
}

bool Thread::install(u64 entry, u64 arg) {
    auto &space = process->space;
    const u64 top = vm::stack_top(slot);
    const u64 address = vm::queue_base(slot);
    const auto stack = top - vm::stack_pages * page_size;
    if (!space.fresh(stack, vm::stack_pages, vm::write))
        return false;
    if (!space.fresh(address, 1, vm::write) || !space.fresh(address + page_size, 1, vm::read)) {
        space.unmap(stack, vm::stack_pages);
        space.unmap(address, 1);
        return false;
    }
    queue.sq = vm::direct<Submissions>(space.physical(address));
    queue.cq = vm::direct<Completions>(space.physical(address + page_size));
    queue.sq->self = address;
    queue.sq->completions = address + page_size;
    queue.sq->tid = id;
    fpu.control = 0x37f;
    fpu.mxcsr = 0x1f80;
    frame.rip = entry;
    frame.rsp = top - 8; // System V C++ function entry alignment
    frame.rdi = arg;
    frame.flags = 0x202;
    frame.cs = 35;
    frame.ss = 27;
    return true;
}

i64 new_thread(Process &p, u64 entry, u64 arg, u64 mask) {
    if (p.thread_count >= threads_per_process)
        return result(Status::limit);
    if (!mask || mask >> arch::cpu_count() || !p.space.physical(entry, vm::execute))
        return result(Status::invalid);
    for (auto &t : threads) {
        if (t.phase != Phase::unused)
            continue;
        t = {};
        t.slot = &t - threads;
        t.process = &p;
        t.id = ++next_tid;
        t.affinity = mask;
        if (!t.install(entry, arg)) {
            t.process = nullptr;
            return result(Status::no_memory);
        }
        ++stats.threads;
        ++p.thread_count;
        make_ready(t);
        return t.id;
    }
    return result(Status::limit);
}

void Thread::discard() {
    auto stack = vm::stack_top(slot) - vm::stack_pages * page_size;
    cancel_word_waits(*process, stack, vm::stack_pages * page_size);
    cancel_word_waits(*process, vm::queue_base(slot), 2 * page_size);
    process->space.unmap(stack, vm::stack_pages);
    process->space.unmap(vm::queue_base(slot), 2);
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
        cap.clear();
    for (auto &mapping : mappings) {
        if (mapping.region)
            mapping.region->drop();
        mapping = {};
    }
    space.destroy();
    head = tail = executing = thread_count = 0;
    interrupt_pending = false;
    serial = supervisor = false;
    listener = nullptr;
    life = Life::unused;
}

void Process::reclaim() {
    if (executing)
        panic("reclaim of active address space");
    if (serial) {
        arch::serial_interrupt(false);
        serial_driver = nullptr;
    }
    disconnect(*this);
    for (auto &t : threads) {
        if (t.process != this)
            continue;
        abandon(t);
        t.phase = Phase::unused;
        t.process = nullptr;
        --stats.threads;
    }
    reset();
    life = Life::zombie;
    --stats.processes;
    pump(*kernel::supervisor);
}
} // namespace kernel
