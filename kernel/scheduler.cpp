#include "trace.hpp"
#include "sync.hpp"
#include "index/ready.hpp"
#include "index/deadlines.hpp"
#include "core.hpp"
#include "arch/x86_64/instructions.hpp"

namespace kernel {
alignas(64) TicketLock scheduler_lock{contention::Group::scheduler};

namespace {
struct alignas(64) Cpu {
    Thread *current;
    vm::Residency *active;
    u64 fs_base;
};

Cpu cpus[arch::max_cpus];
abi::Clock *clock_page;
u32 idle_cpus, pending_wakes;
constinit index::Ready<max_threads, arch::max_cpus> ready;
constinit index::Deadlines<max_threads> timers;
Waiters words[128];

Waiters &bucket(const Process &p, u64 va, u64 shared_pa) {
    // Private addresses stay stable across COW. Shared aliases use the
    // object's physical word. Store full keys on waiters to resolve clashes.
    const auto identity = shared_pa ? shared_pa : va ^ (u64(p.id) << 32);
    return words[(identity * 0x9e3779b97f4a7c15ull) >> 57];
}

u32 user_peak;

void deactivate(Cpu &local, unsigned index) {
    auto *active = __atomic_load_n(&local.active, __ATOMIC_RELAXED);
    if (!active)
        return;
    arch::switch_root(vm::kernel_root());
    __atomic_store_n(&local.active, nullptr, __ATOMIC_RELAXED);
    active->leave(index);
}

// The destination VM lock protects re-entry. A direct handoff owns both
// VM locks until the CPU stops using the outgoing translation.
void select_root(Process &p, unsigned index) {
    auto &local = cpus[index];
    auto *old = __atomic_load_n(&local.active, __ATOMIC_RELAXED);
    auto &residents = p.space.residents();
    if (old == &residents)
        return;
    arch::switch_root(p.space.root());
    if (old)
        old->leave(index);
    residents.enter(index);
    __atomic_store_n(&local.active, &residents, __ATOMIC_RELEASE);
    if (peak_users() < arch::cpu_count()) {
        unsigned active = 0;
        for (unsigned i = 0; i < arch::cpu_count(); ++i)
            if (__atomic_load_n(&cpus[i].active, __ATOMIC_ACQUIRE))
                ++active;
        __atomic_fetch_max(&user_peak, active, __ATOMIC_RELAXED);
    }
}

void restore_thread(Thread &thread, unsigned index, bool switching) {
    auto &local = cpus[index];
    if (switching)
        thread.fpu.load();
    if (switching || local.fs_base != thread.thread_pointer) {
        local.fs_base = thread.thread_pointer;
        arch::write_msr(0xc0000100, local.fs_base);
    }
}

void activate(Thread &thread, unsigned index, bool switching = false) {
    auto &p = *thread.process;
    restore_thread(thread, index, switching);
    arch::select_io(p.io);
    select_root(p, index);
}

// A sender often parks immediately after posting work. Give this CPU
// first chance to pick the receiver, then notify only idle peers with
// eligible work left. The APIC writes themselves run outside the lock.
u32 collect_wakes() {
    auto candidates = pending_wakes & idle_cpus;
    pending_wakes = 0;
    auto useful = ready.count();
    u32 mask = 0;
    while (candidates && useful) {
        const auto cpu = __builtin_ctz(candidates);
        candidates &= candidates - 1;
        if (ready.eligible(cpu)) {
            mask |= 1u << cpu;
            --useful;
        }
    }
    idle_cpus &= ~mask;
    return mask;
}

struct Return {
    arch::Frame *frame{};
    Thread *selected{};
    bool switching{};
    u32 wakes{};

    [[noreturn]] void resume() const {
        for (auto bits = wakes; bits; bits &= bits - 1)
            arch::wake(__builtin_ctz(bits));
        if (!frame)
            arch::idle();
        if (selected) {
            // No scheduler lock is held while acquiring a VM lock.
            Guard memory(selected->process->vm_lock);
            activate(*selected, arch::cpu(), switching);
        }
        if (frame->can_sysret())
            arch::resume_call(frame);
        arch::resume_user(frame);
    }
};

// Local calls have no wait points and never walk user pointers. The active
// root stays published until the CPU can handle a revocation interrupt.
bool local_call(arch::Frame &frame, Thread &t, unsigned index) {
    switch (Call(frame.rax)) {
    case Call::enter: {
        // Only this executing thread advances submitted and consumed.
        // A peer can publish directly to the CQ or set the inbox hint.
        // Changed indices always go through normal credit validation.
        const auto &q = t.queue;
        if (__atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE) != q.cq->submitted ||
            __atomic_load_n(&q.sq->consumed, __ATOMIC_ACQUIRE) != q.consumed ||
            __atomic_load_n(&t.process->incoming, __ATOMIC_ACQUIRE))
            return false;
        const bool empty = __atomic_load_n(&q.cq->tail, __ATOMIC_ACQUIRE) == q.consumed;
        if (empty && frame.rdi && frame.rsi)
            return false;
        frame.rax = empty && frame.rdi ? result(Status::timeout) : 0;
        break;
    }
    case Call::self:
        frame.rax = t.id;
        break;
    case Call::core:
        frame.rax = index;
        break;
    case Call::clock:
        frame.rax = __atomic_load_n(&clock_page->uptime_ms, __ATOMIC_ACQUIRE);
        break;
    case Call::get_thread_pointer:
        frame.rax = t.thread_pointer;
        break;
    case Call::set_thread_pointer:
        if (frame.rdi >= vm::user_end) {
            frame.rax = result(Status::invalid);
            break;
        }
        if (t.thread_pointer != frame.rdi) {
            t.thread_pointer = cpus[index].fs_base = frame.rdi;
            arch::write_msr(0xc0000100, frame.rdi);
        }
        frame.rax = 0;
        break;
    case Call::affinity:
        if (frame.rsi || (frame.rdi && frame.rdi != t.id))
            return false;
        frame.rax = __atomic_load_n(&t.affinity, __ATOMIC_ACQUIRE);
        break;
    default:
        return false;
    }
    return true;
}

Thread *pick(unsigned cpu) {
#ifdef XCORE_PROFILE
    trace::record(trace::Op::schedule, 0, cpu, ready.count(), ready.eligible(cpu),
                  arch::cpu_count());
#endif
    const auto slot = ready.take(cpu);
    return slot == max_threads ? nullptr : &threads[slot];
}

void tick(unsigned cpu) {
    ++stats.timer_irqs[cpu];
    if (cpu)
        return;
    stats.uptime_ms += arch::tick_ms;
    __atomic_store_n(&clock_page->uptime_ms, stats.uptime_ms, __ATOMIC_RELEASE);
    for (;;) {
        const auto slot = timers.expired(stats.uptime_ms);
        if (slot == max_threads)
            break;
        auto &t = threads[slot];
        t.unblock(t.phase == Phase::sleep ? 0 : result(Status::timeout));
    }
}

Return dispatch(Thread *next, u32 previous_id) {
    auto index = arch::cpu();
    auto &local = cpus[index];
    // All kernel code, including the memory primitives, is built with
    // -mgeneral-regs-only. Save a live context only at a real handoff.
    const bool switching = local.current != next;
    if (switching && local.current && local.current->phase != Phase::unused)
        local.current->fpu.save();
    local.current = next;
    if (!next) {
        idle_cpus |= 1u << index;
        arch::select_io({});
        return {nullptr, nullptr, false, collect_wakes()};
    }
    auto &t = *next;
    auto &p = *t.process;
    if (t.id != previous_id) {
        ++stats.context_switches;
        ++stats.switches[index];
    }
    t.phase = Phase::executing;
    if (t.cpu != index) {
        t.cpu = index;
        __atomic_store_n(&t.queue.cq->thread.cpu, index, __ATOMIC_RELEASE);
    }
    ++p.executing;
    return {&t.frame, &t, switching, collect_wakes()};
}
} // namespace

u32 peak_users() {
    return __atomic_load_n(&user_peak, __ATOMIC_RELAXED);
}

void vm::Residency::revoke() {
    auto pending = readers();
    if (!pending)
        return;
    const unsigned index = arch::cpu();
    if (pending & (1u << index)) {
        deactivate(cpus[index], index);
        pending &= ~(1u << index);
    }
    if (!pending)
        return;
    __atomic_store_n(&evict_, 1, __ATOMIC_RELEASE);
    for (; pending; pending &= pending - 1)
        arch::wake(__builtin_ctz(pending));
    // Re-entry needs the VM lock held by the caller. Departing CPUs
    // release their bits before waiting for that lock or the scheduler.
    while (readers())
        arch::relax();
    __atomic_store_n(&evict_, 0, __ATOMIC_RELEASE);
}

void vm::Residency::replace(u64 va, u64 &translation, u64 value) {
    const auto active = readers();
    if (active && active == (1u << arch::cpu())) {
        // Only this CPU has cached the old page. The VM lock prevents
        // new readers until the replacement and invalidation are complete.
        translation = value;
        arch::invalidate(va);
        return;
    }
    if (active)
        revoke();
    translation = value;
}

void acquire_tasks(Guard &state) {
    // No VM lock is held. Cooperate with a concurrent invalidation even
    // when its initiator is holding scheduling state and IF is clear.
    const auto index = arch::cpu();
    auto &local = cpus[index];
    state.acquire(scheduler_lock, [&] {
        if (local.active && local.active->evicting())
            deactivate(local, index);
    });
}

void reschedule(unsigned cpu) {
    arch::wake(cpu);
}

void configure_scheduler(abi::Clock &clock) {
    clock_page = &clock;
    ready.configure(arch::cpu_count());
}

void make_ready(Thread &thread) {
    thread.phase = Phase::runnable;
    ready.push(&thread - threads, thread.affinity);
    if (const auto idle = idle_cpus & ~pending_wakes & thread.affinity)
        pending_wakes |= 1u << __builtin_ctzll(idle);
}

usize wake_waiters(Process &p, u64 va, u64 shared_pa, usize limit) {
    usize count = 0;
    for (auto *t = bucket(p, va, shared_pa).first; t;) {
        auto *next = t->links.next;
        if (t->word_pa == shared_pa && (shared_pa || (t->process == &p && t->word_va == va))) {
            t->unblock(0);
            if (++count == limit)
                break;
        }
        t = next;
    }
    return count;
}

void Thread::detach() {
    const auto slot = this - threads;
    if (phase == Phase::runnable)
        ready.erase(slot);
    if (wait_queue) {
        wait_queue->erase(*this);
        wait_queue = nullptr;
    }
    if (phase == Phase::word && process->word_waits.erase(slot))
        __atomic_fetch_sub(&process->word_wait_count, 1, __ATOMIC_RELEASE);
    if (waiting_for) {
        waiting_for->waiter = nullptr;
        waiting_for = nullptr;
    }
    timers.erase(slot);
}

void Thread::unblock(i64 value) {
    detach();
    if (process->life == Life::running) {
        frame.rax = value;
        make_ready(*this);
    }
}

void Thread::block(Phase reason, u64 timeout) {
    const auto slot = this - threads;
    phase = reason;
    if (reason == Phase::word) {
        wait_queue = &bucket(*process, word_va, word_pa);
        process->word_waits.give(slot);
        __atomic_fetch_add(&process->word_wait_count, 1, __ATOMIC_RELAXED);
    }
    // With every credit already reserved, only a response can wake us.
    if (reason == Phase::event && queue.room())
        wait_queue = &process->receivers;
    if (wait_queue)
        wait_queue->push(*this);
    if (timeout < forever - stats.uptime_ms)
        timers.set(slot, stats.uptime_ms + timeout);
}

[[noreturn]] void enter_scheduler() {
    Return start;
    {
        Guard guard(scheduler_lock);
        start = dispatch(pick(arch::cpu()), 0);
    }
    start.resume();
}

static Return transition(arch::Frame *frame) {
    if (frame->vector == 2)
        arch::halt();
    const auto address = frame->vector == 14 ? arch::fault_address() : 0;
    const unsigned index = arch::cpu();
    auto &local = cpus[index];
    auto *current = local.current;
    const auto vector = frame->vector;
    const bool syscall = current && vector == arch::syscall_vector && frame->rip < vm::user_end &&
                         frame->rsp < vm::user_end;
    if (syscall && local_call(*frame, *current, index))
        return {frame};
    if (!(frame->cs & 3) && (frame->vector < 32 || current)) {
        log("kernel exception on CPU ");
        hex(index);
        log(" vector=");
        hex(frame->vector);
        log(" error=");
        hex(frame->error);
        log(" rip=");
        hex(frame->rip);
        log(" cr2=");
        hex(address);
        panic("kernel exception");
    }
    Guard state;
    Guard memory;
    auto *p = current ? current->process : nullptr;
    const auto previous = current ? current->id : 0;
    if (p && (syscall || vector == 14)) {
        if (!syscall || !handle_control(*current, *frame, state)) {
            // Drop the root before waiting for a writer that may be revoking it.
            if (!memory.try_acquire(p->vm_lock)) {
                deactivate(local, index);
                memory.acquire(p->vm_lock);
            }
            if (syscall)
                handle_syscall(*current, *frame, state);
            else if (!p->space.fault(address, frame->error)) {
                state.acquire(scheduler_lock);
                p->stop(state, -1, frame, address);
            }
        }

        // A private VM operation has no scheduling side effects. A stop
        // or remote affinity change sends an IPI to this pinned thread.
        if (!state || (p->life == Life::running && current->phase == Phase::executing &&
                       (current->affinity & (1ull << index)))) {
            const auto wakes = state ? collect_wakes() : 0;
            state.reset();
            if (memory)
                activate(*current, index);
            // Only re-entry needs the VM lock. An unchanged active root
            // is already counted by every competing invalidation.
            return {frame, local.active ? nullptr : current, false, wakes};
        }
    } else {
        deactivate(local, index);
        state.acquire(scheduler_lock);
        idle_cpus &= ~(1u << index);
        if (vector == arch::timer_vector) {
            arch::end_interrupt();
            tick(index);
        } else if (vector >= arch::irq_base && vector < arch::irq_base + arch::irq_count) {
            interrupt(vector - arch::irq_base);
            arch::end_interrupt();
        } else if (vector == arch::wake_vector) {
            arch::end_interrupt();
        } else if (vector == 255) {
            // Spurious APIC interrupts have no in-service bit to acknowledge.
        } else if (p) {
            p->stop(state, -1, frame, address);
        } else {
            panic("unassigned kernel interrupt");
        }
    }
    Thread *next = nullptr;
    if (p) {
        --p->executing;
        if (p->life == Life::stopping) {
            deactivate(local, index);
            if (!p->executing)
                p->reclaim(state);
        } else if (current->phase == Phase::executing) {
            if (vector == arch::timer_vector || !(current->affinity & (1ull << index))) {
                if (vector == arch::timer_vector)
                    ++stats.preemptions;
                make_ready(*current);
            } else {
                next = current;
            }
        }
    }
    if (!next)
        next = pick(index);
    if (current && current->phase != Phase::unused && (current != next || !memory))
        current->frame = *frame;
    const auto handoff = dispatch(next, previous);
    if (p && next && !memory && local.active && next->process == p) {
        state.reset();
        restore_thread(*next, index, handoff.switching);
        return {handoff.switching ? handoff.frame : frame, nullptr, false, handoff.wakes};
    }
    if (p && next && (memory || next->process != p)) {
        Guard destination;
        // A sibling can keep the root. For a different destination make
        // one nonblocking attempt. A queued VM writer always takes priority.
        if (next->process == p || destination.try_acquire(next->process->vm_lock)) {
            if (destination) {
                select_root(*next->process, index);
                memory.reset();
            }
            state.reset();
            activate(*next, index, handoff.switching);
            return {handoff.switching ? handoff.frame : frame, nullptr, false, handoff.wakes};
        }
    }
    deactivate(local, index);
    return handoff;
}

extern "C" [[noreturn]] void handle_trap(arch::Frame *frame) {
    transition(frame).resume();
}
} // namespace kernel
