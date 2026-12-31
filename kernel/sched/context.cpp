#include "context.hpp"
#include "arch/x86_64/instructions.hpp"
#include "diag/stats.hpp"

namespace kernel {
namespace sched {
namespace {
u32 user_peak;
} // namespace

void deactivate(Cpu &local) {
    auto *active = __atomic_load_n(&local.active, __ATOMIC_RELAXED);
    if (!active)
        return;
    arch::switch_root(vm::kernel_root());
    __atomic_store_n(&local.active, nullptr, __ATOMIC_RELAXED);
    active->leave(local.id());
}

// The destination VM lock protects re-entry. A direct handoff retains
// the outgoing residency bit until CR3 no longer uses its translations.
void select_root(Process &p, Cpu &local) {
    auto *old = __atomic_load_n(&local.active, __ATOMIC_RELAXED);
    auto &residents = p.space.residents();
    if (old == &residents)
        return;
    arch::switch_root(p.space.root());
    if (old)
        old->leave(local.id());
    residents.enter(local.id());
    __atomic_store_n(&local.active, &residents, __ATOMIC_RELEASE);
    if (peak_users() < arch::cpu_count()) {
        __atomic_fetch_max(&user_peak, Cpu::active_count(), __ATOMIC_RELAXED);
    }
}

void restore_thread(Thread &thread, Cpu &local, Registers registers) {
    if (registers == Registers::saved)
        thread.fpu.load();
    if (registers == Registers::saved || local.fs_base != thread.thread_pointer) {
        local.fs_base = thread.thread_pointer;
        arch::write_msr(0xc0000100, local.fs_base);
    }
}

void activate(Thread &thread, Cpu &local, Registers registers) {
    auto &p = *thread.process;
    restore_thread(thread, local, registers);
    arch::select_io(p.devices.io);
    select_root(p, local);
}

void cooperate(Cpu &local) {
    if (local.active) {
        if (local.active->evicting())
            deactivate(local);
        else
            local.active->service(local.id());
    }
}

[[noreturn]] void Resume::resume(Cpu &local) const {
    notify();
    if (action_ == Action::idle)
        arch::idle();
    if (action_ != Action::ready) {
        auto *thread = local.current;
        if (!thread || action_ == Action::poll)
            panic("invalid deferred context switch");
        // No scheduler lock is held while acquiring a VM lock.
        Guard memory(thread->process->vm_lock);
        activate(*thread, local,
                 action_ == Action::switch_thread ? Registers::saved : Registers::live);
    }
    if (frame_->can_sysret())
        arch::resume_call(frame_);
    arch::resume_user(frame_);
}
} // namespace sched

void acquire_tasks(TaskGuard &state) {
    // No VM lock is held. Cooperate with a concurrent invalidation even
    // when its initiator is holding scheduling state and IF is clear.
    auto &local = sched::Cpu::local();
    state.acquire(scheduler_lock, [&] { cooperate(local); });
}

u32 peak_users() {
    return __atomic_load_n(&sched::user_peak, __ATOMIC_RELAXED);
}

void vm::Residency::revoke() {
    advance();
    auto pending = readers();
    if (!pending)
        return;
    auto &local = sched::Cpu::local();
    if (pending & (1u << local.id())) {
        deactivate(local);
        pending &= ~(1u << local.id());
    }
    if (!pending)
        return;
    auto &events = counters.local();
    events.drains.add();
    events.drain_targets.add(__builtin_popcount(pending));
    __atomic_store_n(&evict_, 1, __ATOMIC_RELEASE);
    arch::notify_peers(pending, arch::tlb_vector);
    // Re-entry needs the VM lock held by the caller. Departing CPUs
    // release their bits before waiting for that lock or the scheduler.
    while (readers())
        arch::relax();
    __atomic_store_n(&evict_, 0, __ATOMIC_RELEASE);
}

} // namespace kernel
