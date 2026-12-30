#include "trace.hpp"
#include "core.hpp"
#include "arch/x86_64/instructions.hpp"

namespace kernel {
namespace {
struct alignas(64) Cpu {
    Thread *current;
    u64 active_root;
    bool idle;
};

Cpu cpus[arch::max_cpus];
u64 sequence;
u32 issued;
u32 owner;

// This lock orders the short, nonblocking kernel transitions. User execution
// is parallel. An incoming CPU drops its address space before taking a ticket.
void lock() {
    const auto ticket = __atomic_fetch_add(&issued, 1, __ATOMIC_RELAXED);
    while (__atomic_load_n(&owner, __ATOMIC_ACQUIRE) != ticket)
        arch::relax();
}

void unlock() {
    __atomic_fetch_add(&owner, 1, __ATOMIC_RELEASE);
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
    stats.uptime_ms += arch::tick_ms;
    for (auto &t : threads) {
        if (t.phase != Phase::sleep && t.phase != Phase::word && t.phase != Phase::event)
            continue;
        if (t.deadline <= stats.uptime_ms)
            t.unblock(t.phase == Phase::sleep ? 0 : result(Status::timeout));
    }
}

[[noreturn]] void dispatch(Thread *next, u32 previous_id) {
    auto index = arch::cpu();
    auto &local = cpus[index];
    local.current = next;
    local.idle = !next;
    if (!next) {
        arch::select_io({});
        unlock();
        arch::idle();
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
    arch::write_msr(0xc0000100, t.thread_pointer);
    t.fpu.load();
    const auto root = p.space.root();
    __atomic_store_n(&local.active_root, root, __ATOMIC_RELEASE);
    unsigned active = 0;
    for (unsigned i = 0; i < arch::cpu_count(); ++i)
        if (__atomic_load_n(&cpus[i].active_root, __ATOMIC_ACQUIRE))
            ++active;
    stats.parallel_peak = max(stats.parallel_peak, active);
    unlock();
    arch::switch_root(root);
    arch::resume_user(&t.frame);
}
} // namespace

void vm::synchronize(u64 root) {
    for (unsigned i = 0; i < arch::cpu_count(); ++i) {
        auto *active = &cpus[i].active_root;
        if (__atomic_load_n(active, __ATOMIC_ACQUIRE) != root)
            continue;
        arch::wake(i);
        while (__atomic_load_n(active, __ATOMIC_ACQUIRE) == root)
            arch::relax();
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
    lock();
    dispatch(pick(arch::cpu()), 0);
}

extern "C" [[noreturn]] void handle_trap(arch::Frame *frame) {
    if (frame->vector == 2)
        arch::halt();
    const auto address = frame->vector == 14 ? arch::fault_address() : 0;
    const unsigned index = arch::cpu();
    auto &local = cpus[index];
    auto *current = local.current;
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
    lock();
    local.idle = false;
    auto *p = current ? current->process : nullptr;
    const auto previous = current ? current->id : 0;
    if (current) {
        current->frame = *frame;
        current->fpu.save();
    }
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
    dispatch(next, previous);
}
} // namespace kernel
