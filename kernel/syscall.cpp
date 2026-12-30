#include "trace.hpp"
#include "core.hpp"

namespace kernel {
namespace {
Thread *find_thread(Thread &self, u64 id) {
    if (!id)
        return &self;
    for (auto &t : threads)
        if (t.process == self.process && t.id == id)
            return &t;
    return nullptr;
}

i64 join(Thread &t, u64 id) {
    auto *other = find_thread(t, id);
    if (!other || other == &t)
        return result(Status::invalid);
    if (other->joiner)
        return result(Status::busy);
    if (other->phase == Phase::exited) {
        auto value = u32(other->exit_status);
        other->discard();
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

i64 wait_word(Thread &t, u64 va, u32 expected, u64 timeout) {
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
    t.word_pa = t.process->space.lookup(va)->object ? pa : 0;
    t.word_va = va;
    t.block(Phase::word, timeout);
    return 0;
}

i64 wake_word(Process &p, u64 va, usize limit) {
    if (va % sizeof(u32) || !limit)
        return result(Status::invalid);
    const auto pa = p.space.physical(va);
    if (!pa)
        return result(Status::fault);
    const bool shared = p.space.lookup(va)->object != nullptr;
    usize count = 0;
    for (auto &t : threads) {
        if (t.phase != Phase::word ||
            (shared ? t.word_pa != pa : t.process != &p || t.word_va != va))
            continue;
        t.unblock(0);
        if (++count == limit)
            break;
    }
    return count;
}

i64 invoke(Thread &t, Call call, u64 a, u64 b, u64 c) {
    auto &p = *t.process;
    switch (call) {
    case Call::exit_process:
        p.stop(i32(a));
        return 0;
    case Call::start: {
        if (!p.authorized(Handle{u32(b)}, Rights::launch))
            return result(Status::denied);
        Launch spec;
        if (!p.space.fetch(a, spec))
            return result(Status::fault);
        return encode(launch(&p, spec));
    }
    case Call::publish_port: {
        auto *cap = p.lookup(Handle{u32(a)}, Object::port);
        if (!cap || !has(cap->rights, Rights::bind))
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
        for (auto &other : processes) {
            if (other.life == Life::running && other.id == a && !other.supervisor) {
                if (call == Call::notify) {
                    other.notifications |= b;
                    pump(other);
                } else
                    other.stop(i32(b));
                return 0;
            }
        }
        return result(Status::missing);
    case Call::make_port:
        return p.authorized(Handle{u32(b)}, Rights::allocate_port) ? encode(make_port(p, a != 0))
                                                                   : result(Status::denied);
    case Call::close:
        return result(p.close(Handle{u32(a)}));
    case Call::shutdown:
        if (!p.authorized(Handle{u32(a)}, Rights::power))
            return result(Status::denied);
        log("xCore: shutdown\n");
        trace::dump();
        arch::shutdown();
        return result(Status::unsupported);
    case Call::thread_create:
        return encode(new_thread(p, a, b, c));
    case Call::thread_exit:
        end_thread(t, i32(a));
        return 0;
    case Call::set_thread_pointer:
        if (a >= vm::user_end)
            return result(Status::invalid);
        t.thread_pointer = a;
        return 0;
    case Call::get_thread_pointer:
        return t.thread_pointer;
    case Call::join:
        return join(t, a);
    case Call::affinity: {
        auto *other = find_thread(t, a);
        if (!other || other->phase == Phase::exited || b >> arch::cpu_count())
            return result(Status::invalid);
        if (!b)
            return other->affinity;
        other->affinity = b;
        if (other->phase == Phase::executing && other != &t && !(b & (1ull << other->cpu)))
            reschedule(other->cpu);
        return 0;
    }
    case Call::self:
        return t.id;
    case Call::core:
        return arch::cpu();
    case Call::yield:
        make_ready(t);
        return 0;
    case Call::wait_word:
        return wait_word(t, a, u32(b), c);
    case Call::wake_word:
        return wake_word(p, a, b);
    case Call::sleep:
        if (!a)
            make_ready(t);
        else
            t.block(Phase::sleep, a);
        return 0;
    case Call::clock:
        return stats.uptime_ms;
    case Call::stats:
        stats.cpus = arch::cpu_count();
        stats.free_pages = vm::free_count();
        stats.memory_objects = Region::count();
        stats.demand_faults = vm::counters.demand_faults;
        stats.cow_copies = vm::counters.cow_copies;
        return p.space.store(a, stats) ? 0 : result(Status::fault);
    case Call::create_memory:
        return encode(p.memory(a));
    case Call::memory_size: {
        auto *cap = p.lookup(Handle{u32(a)}, Object::region);
        return cap ? i64(cap->region->length) : result(Status::denied);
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
        auto status = call == Call::unmap ? p.space.unmap(a, b)
                                          : p.space.protect(a, b, Access(c), call == Call::seal);
        if (status == Status::ok && (call == Call::unmap || !c))
            p.cancel_waits(a, b);
        return result(status);
    }
    case Call::snapshot:
        return encode(p.space.snapshot(a, b));
    case Call::fork_process:
        return encode(fork_process(t));
    case Call::wait_process:
        return wait_process(t, a);
    case Call::enter:
        return enter(t, a != 0, b);
    case Call::reply: {
        Message message{};
        if (c && !p.space.fetch(c, message))
            return result(Status::fault);
        return respond(p, a, Status(b), message);
    }
    case Call::describe_handle: {
        auto *cap = p.lookup(Handle{u32(a)});
        if (!cap)
            return result(Status::denied);
        HandleInfo info{{cap->kind, 0, 0}, cap->rights, cap->badge};
        if (cap->kind == Object::io_ports || cap->kind == Object::interrupt)
            info.resource = cap->device->range;
        return p.space.store(b, info) ? 0 : result(Status::fault);
    }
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
    }
    return result(Status::unsupported);
}
} // namespace

void handle_syscall(Thread &t) {
    auto &f = t.frame;
    f.rax = invoke(t, Call(f.rax), f.rdi, f.rsi, f.rdx);
}
} // namespace kernel
