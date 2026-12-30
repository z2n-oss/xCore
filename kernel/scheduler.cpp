#include "trace.hpp"
#include "sync.hpp"
#include "core.hpp"
#include "arch/x86_64/instructions.hpp"

namespace kernel {
namespace {
struct alignas(64) Cpu {
    Thread *current;
    u64 active_root;
    u64 fs_base;
    bool idle;
};

Cpu cpus[arch::max_cpus];
u64 sequence;
alignas(64) TicketLock scheduler_lock;

struct Return {
    u64 root{};
    arch::Frame *frame{};

    [[noreturn]] void resume() const {
        if (!frame)
            arch::idle();
        if (root)
            arch::switch_root(root);
        if (frame->can_sysret())
            arch::resume_call(frame);
        arch::resume_user(frame);
    }
};

// These queries have no memory operands or wait points. The caller stays
// pinned and its active translation remains published, so a revocation IPI
// will still be observed on return to user mode.
bool query(arch::Frame &frame, const Thread &t, unsigned index) {
    switch (Call(frame.rax)) {
    case Call::self:
        frame.rax = t.id;
        break;
    case Call::core:
        frame.rax = index;
        break;
    case Call::clock:
        frame.rax = __atomic_load_n(&stats.uptime_ms, __ATOMIC_RELAXED);
        break;
    case Call::get_thread_pointer:
        frame.rax = t.thread_pointer;
        break;
    default:
        return false;
    }
    return true;
}

Thread *pick(unsigned cpu) {
    Thread *best = nullptr;
#ifdef XCORE_PROFILE
    u32 eligible = 0, runnable = 0;
    for (const auto &t : threads) {
        if (t.phase == Phase::runnable && t.process->life == Life::running) {
            ++runnable;
            if (t.affinity & (1ull << cpu))
                ++eligible;
        }
    }
    trace::record(trace::Op::schedule, 0, cpu, runnable, eligible, arch::cpu_count());
#endif
    for (auto &t : threads) {
        if (t.phase != Phase::runnable || !(t.affinity & (1ull << cpu)) ||
            t.process->life != Life::running)
            continue;
        if (!best || t.order < best->order)
            best = &t;
    }
    return best;
}

void tick(unsigned cpu) {
    ++stats.timer_irqs[cpu];
    if (cpu)
        return;
    __atomic_store_n(&stats.uptime_ms, stats.uptime_ms + arch::tick_ms, __ATOMIC_RELAXED);
    for (auto &t : threads) {
        if (t.phase != Phase::sleep && t.phase != Phase::word && t.phase != Phase::event)
            continue;
        if (t.deadline <= stats.uptime_ms)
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
    local.idle = !next;
    if (!next) {
        arch::select_io({});
        return {};
    }
    auto &t = *next;
    auto &p = *t.process;
    if (t.id != previous_id) {
        ++stats.context_switches;
        ++stats.switches[index];
    }
    t.phase = Phase::executing;
    t.cpu = index;
    ++p.executing;
    arch::select_io(p.io);
    if (switching || local.fs_base != t.thread_pointer) {
        local.fs_base = t.thread_pointer;
        arch::write_msr(0xc0000100, local.fs_base);
    }
    if (switching)
        t.fpu.load();
    const auto root = p.space.root();
    __atomic_store_n(&local.active_root, root, __ATOMIC_RELEASE);
    if (stats.parallel_peak < arch::cpu_count()) {
        unsigned active = 0;
        for (unsigned i = 0; i < arch::cpu_count(); ++i)
            if (__atomic_load_n(&cpus[i].active_root, __ATOMIC_ACQUIRE))
                ++active;
        stats.parallel_peak = max(stats.parallel_peak, active);
    }
    return {root, &t.frame};
}
} // namespace

void vm::synchronize(u64 root) {
    u32 pending = 0;
    for (unsigned i = 0; i < arch::cpu_count(); ++i) {
        if (__atomic_load_n(&cpus[i].active_root, __ATOMIC_ACQUIRE) == root) {
            pending |= 1u << i;
            arch::wake(i);
        }
    }
    while (pending) {
        const auto i = __builtin_ctz(pending);
        while (__atomic_load_n(&cpus[i].active_root, __ATOMIC_ACQUIRE) == root)
            arch::relax();
        pending &= pending - 1;
    }
}

void reschedule(unsigned cpu) {
    arch::wake(cpu);
}

void make_ready(Thread &thread) {
    thread.phase = Phase::runnable;
    thread.order = ++sequence;
    for (unsigned i = 0; i < arch::cpu_count(); ++i) {
        if (cpus[i].idle && (thread.affinity & (1ull << i)) && i != arch::cpu()) {
            cpus[i].idle = false;
            arch::wake(i);
            break;
        }
    }
}

void Thread::unblock(i64 value) {
    if (process->life != Life::running)
        return;
    frame.rax = value;
    make_ready(*this);
}

void Thread::block(Phase reason, u64 timeout) {
    phase = reason;
    deadline = timeout >= forever - stats.uptime_ms ? forever : stats.uptime_ms + timeout;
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
    if (current && frame->vector == arch::syscall_vector && frame->rip < vm::user_end &&
        frame->rsp < vm::user_end && query(*frame, *current, index))
        return {0, frame};
    if (current) {
        arch::switch_root(vm::kernel_root());
        __atomic_store_n(&local.active_root, 0, __ATOMIC_RELEASE);
    }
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
    Guard guard(scheduler_lock);
    local.idle = false;
    auto *p = current ? current->process : nullptr;
    const auto previous = current ? current->id : 0;
    if (current)
        current->frame = *frame;
    const auto vector = frame->vector;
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
    } else if (p && p->life == Life::running) {
        if (vector == arch::syscall_vector && frame->rip < vm::user_end &&
            frame->rsp < vm::user_end)
            handle_syscall(*current);
        else if (vector != 14 || !p->space.fault(address, frame->error))
            p->stop(-1, frame, address);
    } else if (!p) {
        panic("unassigned kernel interrupt");
    }

    Thread *next = nullptr;
    if (p) {
        --p->executing;
        if (p->life == Life::stopping) {
            if (!p->executing)
                p->reclaim();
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
    return dispatch(next, previous);
}

extern "C" [[noreturn]] void handle_trap(arch::Frame *frame) {
    transition(frame).resume();
}
} // namespace kernel
