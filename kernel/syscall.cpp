#include "trace.hpp"
#include "core.hpp"

namespace kernel {
namespace {
i64 join(Thread &t, u64 id, Guard &state) {
    auto *other = find_thread(t, id);
    if (!other || other == &t)
        return result(Status::invalid);
    if (other->joiner)
        return result(Status::busy);
    if (other->phase == Phase::exited) {
        auto value = u32(other->exit_status);
        other->discard(state);
        return value;
    }
    // A joiner chain points back toward the waiting threads.
    for (auto *cursor = &t; cursor; cursor = cursor->joiner)
        if (cursor == other)
            return result(Status::conflict);
    other->joiner = &t;
    t.block(Phase::join);
    return 0;
}

i64 wait_word(Thread &t, u64 va, u32 expected, u64 timeout, Guard &state) {
    if (va % sizeof(u32))
        return result(Status::invalid);
    const auto pa = t.process->space.physical(va);
    if (!pa)
        return result(Status::fault);
    // Private waits follow the address through COW. The physical key is
    // stable across aliases for explicitly shared objects only.
    if (__atomic_load_n(vm::direct<u32>(pa), __ATOMIC_ACQUIRE) != expected)
        return result(Status::conflict);
    if (!timeout)
        return result(Status::timeout);
    state.acquire(scheduler_lock);
    if (t.process->life != Life::running)
        return result(Status::cancelled);
    // Pair the final value check and insertion with wake_waiters.
    if (__atomic_load_n(vm::direct<u32>(pa), __ATOMIC_ACQUIRE) != expected)
        return result(Status::conflict);
    t.word_pa = t.process->space.lookup(va)->object ? pa : 0;
    t.word_va = va;
    t.block(Phase::word, timeout);
    return 0;
}

i64 wake_word(Process &p, u64 va, usize limit, Guard &state) {
    if (va % sizeof(u32) || !limit)
        return result(Status::invalid);
    const auto *area = p.space.lookup(va);
    if (!area || !allows(area->access, Access::read))
        return result(Status::fault);
    // The VM lock excludes new private waiters. A shared alias can still
    // have waiters in a different process, even if this process has none.
    if (!area->object && !__atomic_load_n(&p.word_wait_count, __ATOMIC_ACQUIRE))
        return 0;
    const auto shared = area->object ? p.space.physical(va) : 0;
    if (area->object && !shared)
        return result(Status::fault);
    state.acquire(scheduler_lock);
    return wake_waiters(p, va, shared, limit);
}

i64 invoke(Thread &t, const arch::Frame &frame, Guard &state) {
    auto &p = *t.process;
    const auto call = Call(frame.rax);
    const auto a = frame.rdi, b = frame.rsi, c = frame.rdx;

    // The executing thread pins its process and owns the VM lock. Acquire
    // scheduler state only for handles, other tasks, delivery or blocking.
    switch (call) {
    case Call::close:
        return result(p.close(Handle{u32(a)}));
    case Call::create_memory:
        return encode(p.memory(a));
    case Call::describe_handle: {
        Guard table(p.table_lock);
        auto *cap = p.lookup(Handle{u32(a)});
        if (!cap)
            return result(Status::denied);
        HandleInfo info{{cap->kind, 0, 0}, cap->rights, cap->badge};
        if (cap->kind == Object::io_ports || cap->kind == Object::interrupt)
            info.resource = cap->device->range;
        table.reset();
        return p.space.store(b, info) ? 0 : result(Status::fault);
    }
    case Call::map: {
        MapRequest request;
        if (!p.space.fetch(a, request))
            return result(Status::fault);
        return encode(p.map(request));
    }
    case Call::unmap:
    case Call::protect:
    case Call::seal: {
        if (call != Call::unmap && c > u32(Access::all))
            return result(Status::invalid);
        const bool cancel =
            (call == Call::unmap || !c) && __atomic_load_n(&p.word_wait_count, __ATOMIC_ACQUIRE);
        // The VM lock excludes new waits on this range. Keep shared
        // identities alive through cancellation, but never wait for a TLB
        // acknowledgment or free the final object under scheduler state.
        vm::RetiredAreas removed;
        auto status = call == Call::unmap ? p.space.unmap(a, b, false, cancel ? &removed : nullptr)
                                          : p.space.protect(a, b, Access(c), call == Call::seal);
        if (status == Status::ok && cancel) {
            Guard tasks(scheduler_lock);
            p.cancel_waits(a, b);
        }
        return result(status);
    }
    case Call::snapshot:
        return encode(p.space.snapshot(a, b));
    case Call::wait_word:
        return wait_word(t, a, u32(b), c, state);
    case Call::wake_word:
        return wake_word(p, a, b, state);
    case Call::reply: {
        Message message{};
        if (c && !p.space.fetch(c, message))
            return result(Status::fault);
        state.acquire(scheduler_lock);
        if (p.life != Life::running)
            return result(Status::cancelled);
        return respond(p, a, Status(b), message);
    }
    default:
        break;
    }
    state.acquire(scheduler_lock);
    if (p.life != Life::running)
        return result(Status::cancelled);
    switch (call) {
    case Call::exit_process:
        p.stop(state, i32(a));
        return 0;
    case Call::start: {
        if (!p.authorized(Handle{u32(b)}, Rights::launch))
            return result(Status::denied);
        Launch spec;
        if (!p.space.fetch(a, spec))
            return result(Status::fault);
        return encode(launch(&p, spec, state));
    }
    case Call::publish_port: {
        auto *cap = p.lookup(Handle{u32(a)}, Object::port);
        if (!cap || !has(cap->rights, Rights::bind) || cap->port->anonymous)
            return result(Status::denied);
        const auto *server = cap->port->server;
        if (!server || server->id != b || server->life != Life::running)
            return result(Status::missing);
        cap->port->published = c != 0;
        return 0;
    }
    case Call::notify:
    case Call::stop:
        if (!p.authorized(Handle{u32(c)}, Rights::manage))
            return result(Status::denied);
        if (auto *other = find_process(a);
            other && other->life == Life::running && !other->supervisor) {
            if (call == Call::notify) {
                other->notifications |= b;
                pump(*other);
            } else
                other->stop(state, i32(b));
            return 0;
        }
        return result(Status::missing);
    case Call::make_port:
        if (a == 1 && !b)
            return encode(make_port(p, PortMode::anonymous));
        if (!p.authorized(Handle{u32(b)}, Rights::allocate_port))
            return result(Status::denied);
        return encode(make_port(p, a ? PortMode::bound : PortMode::detached));
    case Call::shutdown:
        if (!p.authorized(Handle{u32(a)}, Rights::power))
            return result(Status::denied);
        log("xCore: shutdown\n");
        contention::dump();
        trace::dump();
        arch::shutdown();
        return result(Status::unsupported);
    case Call::thread_create:
        return encode(new_thread(p, a, b, c, state));
    case Call::thread_exit:
        end_thread(t, i32(a), state);
        return 0;
    case Call::join:
        return join(t, a, state);
    case Call::stats: {
        auto snapshot = stats;
        state.reset();
        read_cpu_stats(snapshot);
        snapshot.parallel_peak = peak_users();
        snapshot.kernel_parallel_peak =
            __atomic_load_n(&vm::counters.snapshot_peak, __ATOMIC_RELAXED);
        snapshot.free_pages = vm::free_count();
        snapshot.memory_objects = Region::count();
        return p.space.store(a, snapshot) ? 0 : result(Status::fault);
    }
    case Call::fork_process:
        return encode(fork_process(t, frame, state));
    case Call::claim: {
        if (!p.authorized(Handle{u32(a)}, Rights::hardware))
            return result(Status::denied);
        Resource resource;
        return p.space.fetch(b, resource) ? encode(p.claim(resource)) : result(Status::fault);
    }
    case Call::enable_io:
        return p.use_device(Handle{u32(a)}, Object::io_ports);
    case Call::interrupt_ack:
        return p.use_device(Handle{u32(a)}, Object::interrupt);
    default:
        return result(Status::unsupported);
    }
}
} // namespace

// A live thread pins its ring pages and task slot until dispatch. These
// calls need no walk of the caller's memory and cannot change I/O leases.
bool handle_control(Thread &t, arch::Frame &frame, Guard &state) {
    auto &p = *t.process;
    const auto a = frame.rdi, b = frame.rsi;
    const auto route = [&](auto work) {
        acquire_tasks(state);
        frame.rax = p.life == Life::running ? work() : result(Status::cancelled);
        return true;
    };
    switch (Call(frame.rax)) {
    case Call::enter:
        frame.rax = enter(t, a != 0, b, state);
        return true;
    case Call::affinity:
        return route([&]() -> i64 {
            auto *other = find_thread(t, a);
            if (!other || other->phase == Phase::exited || b >> arch::cpu_count())
                return result(Status::invalid);
            if (!b)
                return other->affinity;
            if (b == other->affinity)
                return 0;
            __atomic_store_n(&other->affinity, b, __ATOMIC_RELEASE);
            __atomic_store_n(&other->queue.cq->thread.affinity, b, __ATOMIC_RELEASE);
            if (other->phase == Phase::scheduled && other != &t && !(b & (1ull << other->cpu)))
                reconsider(*other);
            return 0;
        });
    case Call::wait_process:
        return route([&] { return wait_process(t, a); });
    case Call::memory_size: {
        Guard table(p.table_lock);
        auto *cap = p.lookup(Handle{u32(a)}, Object::region);
        frame.rax = cap ? i64(cap->region->length) : result(Status::denied);
        return true;
    }
    case Call::sleep:
        return route([&] {
            t.block(Phase::sleep, a);
            return 0;
        });
    default:
        return false;
    }
}

void handle_syscall(Thread &t, arch::Frame &frame, Guard &state) {
    frame.rax = invoke(t, frame, state);
}
} // namespace kernel
