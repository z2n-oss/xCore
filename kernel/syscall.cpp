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
    // Compare and enqueue while serialized with wake and unmap. The physical
    // key also works if another process maps this word at a different VA.
    if (__atomic_load_n(vm::direct<u32>(pa), __ATOMIC_ACQUIRE) != expected)
        return result(Status::conflict);
    if (!timeout)
        return result(Status::timeout);
    t.word_pa = pa;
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
    usize count = 0;
    for (auto &t : threads) {
        if (t.phase != Phase::word || t.word_pa != pa)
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
        if (!p.supervisor)
            return result(Status::denied);
        Launch spec;
        if (!p.space.fetch(a, spec))
            return result(Status::fault);
        return launch(&p, spec);
    }
    case Call::stop:
        if (!p.supervisor)
            return result(Status::denied);
        for (auto &other : processes) {
            if (other.life == Life::running && other.id == a && !other.supervisor) {
                other.stop(i32(b));
                return 0;
            }
        }
        return result(Status::missing);
    case Call::make_port:
        return make_port(p, a != 0);
    case Call::close:
        return result(p.close(Handle{u32(a)}));
    case Call::shutdown:
        if (!p.supervisor)
            return result(Status::denied);
        log("xCore: shutdown\n");
        arch::shutdown();
        return result(Status::unsupported);
    case Call::thread_create:
        return new_thread(p, a, b, c);
    case Call::thread_exit:
        end_thread(t, i32(a));
        return 0;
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
        return p.space.store(a, stats) ? 0 : result(Status::fault);
    case Call::create_memory:
        return p.memory(a);
    case Call::map:
        return p.map(Handle{u32(a)}, b != 0);
    case Call::unmap:
        return result(p.unmap(a));
    case Call::enter:
        return enter(t, a != 0, b);
    case Call::reply: {
        Message message{};
        if (c && !p.space.fetch(c, message))
            return result(Status::fault);
        return respond(p, a, Status(b), message);
    }
    case Call::interrupt_ack:
        if (!p.serial)
            return result(Status::denied);
        arch::serial_interrupt(true);
        return 0;
    }
    return result(Status::unsupported);
}
} // namespace

void handle_syscall(Thread &t) {
    auto &f = t.frame;
    f.rax = invoke(t, Call(f.rax), f.rdi, f.rsi, f.rdx);
}
} // namespace kernel
