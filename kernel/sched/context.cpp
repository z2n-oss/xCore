#include "context.hpp"
#include "arch/x86_64/instructions.hpp"

namespace kernel {
namespace sched {
void deactivate(Cpu &local) {
    auto *active = local.active;
    if (!active)
        return;
    arch::switch_root(vm::kernel_root());
    local.active = nullptr;
    active->leave(local.id());
}

// The destination VM lock protects re-entry. A direct handoff retains
// the outgoing residency bit until CR3 no longer uses its translations.
void select_root(Process &p, Cpu &local) {
    auto *old = local.active;
    auto &residents = p.space.residents();
    if (old == &residents)
        return;
    arch::switch_root(p.space.root());
    if (old)
        old->leave(local.id());
    residents.enter(local.id());
    local.active = &residents;
}

void restore_thread(Thread &thread) {
    thread.fpu.load();
    thread.bases.load();
}

void activate(Thread &thread, Cpu &local, Registers registers) {
    auto &p = *thread.process;
    if (registers == Registers::saved)
        restore_thread(thread);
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
    local.flush_wakes();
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

void task_wait() {
    // The caller may be waiting with interrupts masked and a live root.
    sched::cooperate(sched::Cpu::local());
}

void vm::Residency::revoke() {
    advance();
    auto &local = sched::Cpu::local();
    if (local.active == this)
        deactivate(local);
    if (!readers())
        return;
    __atomic_store_n(&evict_, 1, __ATOMIC_RELEASE);
    const auto sent = request_.evict(
        [](u64 targets, unsigned base) { arch::notify_peers(targets, arch::tlb_vector, base); });
    if (sent) {
        auto &events = counters.local();
        events.drains.add();
        events.drain_targets.add(sent);
        // Re-entry needs the VM lock held by the caller. Departing CPUs
        // release their bits before waiting for that lock or the scheduler.
        while (readers())
            arch::relax();
    }
    __atomic_store_n(&evict_, 0, __ATOMIC_RELEASE);
}

} // namespace kernel
