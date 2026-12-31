#include "index/parking.hpp"
#include "dispatch.hpp"
#include "timer.hpp"
#include "scheduler.hpp"
#include "task/process.hpp"
#include "task/thread.hpp"
#include "arch/x86_64/instructions.hpp"

namespace kernel {
using namespace sched;
alignas(64) constinit TaskLock scheduler_lock;

namespace {
struct Placement : index::Parking, index::Loads<arch::max_cpus> {
} placement;

unsigned choose(const Thread &thread, Cpu &local) {
    const auto mask = u32(thread.affinity);
    if (!(mask & (mask - 1)))
        return __builtin_ctz(mask);
    // A client and its service usually alternate. Leave them on the
    // CPU that just sent the request unless it has a backlog.
    if (thread.phase == Phase::event && (mask & (1u << local.id())) &&
        placement.count(local.id()) <= 1)
        return local.id();
    if (auto idle = mask & placement.idle())
        return __builtin_ctz(idle);
    auto best = unsigned(__builtin_ctz(mask));
    for (auto bits = mask & (mask - 1); bits; bits &= bits - 1) {
        const auto i = unsigned(__builtin_ctz(bits));
        if (placement.count(i) < placement.count(best))
            best = i;
    }
    return best;
}

// Every path publishes exactly one assignment. Once the post succeeds
// the receiver may immediately reuse the slot and all its links.
void publish(Thread &thread, Cpu &local, unsigned target, Assignment assignment) {
    const auto slot = unsigned(&thread - threads);
    if (assignment == Assignment::additional)
        placement.arrive(target, local.id());
    if (thread.cpu != target) {
        thread.cpu = target;
        __atomic_store_n(&thread.queue.cq->thread.cpu, target, __ATOMIC_RELEASE);
    }
    thread.assigned = true;
    thread.phase = Phase::scheduled;
    if (local.id() == target) {
        local.enqueue(slot);
        return;
    }
    Cpu::post(target, slot);
    local.notifications |= placement.claim(1u << target);
}

void assign(Thread &thread, Cpu &local) {
    publish(thread, local, choose(thread, local), Assignment::additional);
}

void unassign(Thread &thread, Process &process, Cpu &local) {
    if (!thread.assigned || !placement.count(local.id()))
        panic("missing CPU assignment");
    thread.assigned = false;
    if (process.life == Life::stopping) {
        if (!process.departures)
            panic("unexpected CPU departure");
        --process.departures;
    }
    placement.depart(local.id());
}

// A local rotation changes neither ownership nor the runnable set.
// No shared lock, remote counter, or CR3 write is needed for siblings.
Resume rotate(arch::Frame *frame, Cpu &local) {
    auto &old = *local.current;
    auto *next = local.take();
    if (!next)
        return Resume::resume_current(local, *frame);
    save(old, *frame);
    local.enqueue(&old - threads);
    local.current = next;
    local.switches.add();
    if (next->process == old.process && local.active) {
        restore_thread(*next, local, Registers::saved);
        return Resume::ready(next->frame);
    }
    deactivate(local);
    return Resume::switch_to(*next);
}

// Process stop and affinity changes at the owner. The running thread
// is handled separately since its live state can still be in registers.
void reconsider_ready(Cpu &local, TaskGuard &state) {
    while (local.changes.pending()) {
        local.admit();
        local.changes.drain([&](unsigned slot) {
            // A previous callback can reap a process and drop the
            // scheduler lock. Admit any slots published during that gap.
            if (!local.ready.contains(slot)) {
                local.admit();
                if (!local.ready.contains(slot))
                    return;
            }
            auto &t = threads[slot];
            auto &p = *t.process;
            if (p.life == Life::running && (t.affinity & (1ull << local.id())))
                return;
            local.ready.erase(slot);
            unassign(t, p, local);
            if (p.life == Life::running)
                assign(t, local);
            else if (!p.departures)
                p.reclaim(state);
        });
    }
}

Resume dispatch(Thread *next, Cpu &local) {
    local.current = next;
    if (!next) {
        placement.set_idle(1u << local.id(), true);
        arch::select_io({});
        return Resume::idle(local.collect_wakes());
    }
    local.switches.add();
    return Resume::switch_to(*next, local.collect_wakes());
}
} // namespace

void reconsider(Thread &thread) {
    Cpu::reconsider(thread.cpu, &thread - threads);
}

void make_ready(Thread &thread) {
    assign(thread, Cpu::local());
}

[[noreturn]] void enter_scheduler() {
    auto &local = Cpu::local();
    auto start = Resume::idle();
    {
        TaskGuard guard(scheduler_lock);
        reconsider_ready(local, guard);
        local.admit();
        start = dispatch(local.take(), local);
    }
    start.resume(local);
}

void sched::ready_local(Thread &thread, Cpu &local) {
    publish(thread, local, local.id(), Assignment::additional);
}

Assignment sched::resume_peer(Thread &peer, Cpu &local, Assignment requested) {
    const bool ipc = peer.phase == Phase::event;
    peer.detach();
    peer.frame.rax = 0;
    unsigned target = peer.cpu;
    if (requested == Assignment::replace_local && !local.ready.count() &&
        (peer.affinity & (1ull << local.id())))
        target = local.id();
    else if (!(peer.affinity & (1ull << target)))
        target = __builtin_ctzll(peer.affinity);
    if (ipc)
        (target == local.id() ? local.local_wakes : local.remote_wakes).add();
    const auto actual = target == local.id() ? requested : Assignment::additional;
    publish(peer, local, target, actual);
    return actual;
}

// Return true if the owner can park. A simultaneous poster either
// supplied work for this drain or owes an interrupt to the owner.
static bool park_empty(Cpu &local) {
    const auto mask = 1u << local.id();
    placement.park(mask);
    local.admit();
    if (!local.ready.count())
        return true;
    (void)placement.claim(mask);
    return false;
}

Resume sched::after_block(Cpu &local, Assignment assignment, Idle idle) {
    if (assignment == Assignment::additional) {
        const bool poll = idle == Idle::poll;
        placement.depart(local.id());
        local.admit();
        if (!local.ready.count() && (poll || park_empty(local))) {
            local.current = nullptr;
            if (!poll) {
                arch::select_io({});
                deactivate(local);
            }
            // Release every claim and send outgoing wakeups before polling.
            const auto wakes = local.collect_wakes();
            return poll ? Resume::poll(wakes) : Resume::idle(wakes);
        }
    }
    auto *next = &local.take_ready();
    local.current = next;
    local.switches.add();
    const auto wakes = local.collect_wakes();
    Guard destination;
    if (local.active == &next->process->space.residents()) {
        restore_thread(*next, local, Registers::saved);
        return Resume::ready(next->frame, wakes);
    }
    if (destination.try_acquire(next->process->vm_lock)) {
        activate(*next, local, Registers::saved);
        return Resume::ready(next->frame, wakes);
    }
    deactivate(local);
    return Resume::switch_to(*next, wakes);
}

namespace {
enum class Rotation : u8 { keep, rotate, donate };

bool runnable(const Thread &thread, const Process &process, const Cpu &local) {
    return process.life == Life::running && thread.phase == Phase::scheduled &&
           (thread.affinity & (1ull << local.id()));
}

Resume keep_current(Cpu &local, arch::Frame &frame, SwitchLocks &locks) {
    const auto wakes = local.collect_wakes();
    locks.tasks.reset();
    if (locks.memory)
        activate(*local.current, local);
    // Re-entry needs the VM lock. An unchanged active root is already
    // counted by every competing invalidation.
    return Resume::resume_current(local, frame, wakes);
}

// Ordered entry only. The pre-call owner is pinned by the assignment even
// if an exit has already detached the thread from the process table.
Resume reschedule(Cpu &local, arch::Frame *frame, Process *p, SwitchLocks &locks,
                  Rotation rotation) {
    auto &[memory, state] = locks;
    auto *current = local.current;
    // A slot stays assigned across temporary lock drops in the syscall.
    // Complete migration only after saving the live register file. Reap
    // can drop scheduler state, so recheck the caller after each batch.
    for (;;) {
        if (current && (!runnable(*current, *p, local) ||
                        (rotation == Rotation::donate && (current->affinity & placement.idle())))) {
            local.current = nullptr;
            unassign(*current, *p, local);
            if (p->life == Life::stopping) {
                deactivate(local);
                memory.reset();
                if (!p->departures)
                    p->reclaim(state);
            } else if (current->phase != Phase::unused && current->phase != Phase::exited) {
                save(*current, *frame);
                if (current->phase == Phase::scheduled)
                    assign(*current, local);
            }
            // This CPU has relinquished the slot. Reconsidering the
            // queue can now recycle it before the next iteration.
            current = nullptr;
        }
        if (!local.changes.pending())
            break;
        // Never retain an unassigned root or its guard while reaping
        // another process, which can allow a slot to be recycled.
        deactivate(local);
        if (!current)
            memory.reset();
        reconsider_ready(local, state);
    }

    local.admit();
    if (current) {
        if (rotation == Rotation::keep || !local.ready.count())
            return keep_current(local, *frame, locks);
        save(*current, *frame);
        local.enqueue(current - threads);
    }
    auto *next = local.take();
    const auto handoff = dispatch(next, local);
    if (next && p && next->process == p && (memory || local.active)) {
        state.reset();
        if (memory)
            activate(*next, local, Registers::saved);
        else
            restore_thread(*next, local, Registers::saved);
        return handoff.activated();
    }
    if (next && local.active) {
        Guard destination;
        // No blocking VM acquisition under scheduler state. A direct root
        // switch also retires the unassigned caller's final residency bit.
        if (destination.try_acquire(next->process->vm_lock)) {
            select_root(*next->process, local);
            memory.reset();
            state.reset();
            activate(*next, local, Registers::saved);
            return handoff.activated();
        }
    }
    deactivate(local);
    return handoff;
}
} // namespace

Resume sched::finish_call(Cpu &local, arch::Frame &frame, Process &process, SwitchLocks &locks) {
    // A private VM operation has no scheduling side effects. A stop or
    // remote affinity change sends an IPI to this pinned thread.
    if (!locks.tasks || (!local.changes.pending() && runnable(*local.current, process, local)))
        return keep_current(local, frame, locks);
    return reschedule(local, &frame, &process, locks, Rotation::keep);
}

// A requested owner check or a stop must precede ordinary selection.
Result<Resume> sched::try_posted(Cpu &local, arch::Frame &frame) {
    local.admit();
    if (local.changes.pending())
        return std::unexpected(Status::busy);
    if (local.current)
        return Resume::ready(frame);
    if (!local.ready.count() || (placement.idle() & (1u << local.id())))
        return std::unexpected(Status::busy);
    return dispatch(local.take(), local);
}

Resume sched::end_slice(Cpu &local, arch::Frame &frame, SliceEnd cause) {
    // Drain before checking control messages. A cancellation for any
    // newly admitted slot must be observed before selecting that slot.
    auto *current = local.current;
    const bool timer = cause == SliceEnd::timer;
    local.admit();
    const bool expired = !timer || expire_local(local);
    // Donate at most one task per quantum. Only the owner sees its FIFO.
    const bool balance = timer && current && local.ready.count() &&
                         (__atomic_load_n(&current->affinity, __ATOMIC_ACQUIRE) & placement.idle());
    if (!balance && expired && !local.changes.pending()) {
        if (current)
            return rotate(&frame, local);
        if (!local.ready.count())
            return Resume::idle();
        (void)placement.claim(1u << local.id());
        return dispatch(local.take(), local);
    }
    SwitchLocks locks;
    acquire_tasks(locks.tasks);
    placement.set_idle(1u << local.id(), false);
    if (timer)
        expire(local);
    return reschedule(local, &frame, current ? current->process : nullptr, locks,
                      balance ? Rotation::donate : Rotation::rotate);
}

void sched::SwitchLocks::enter_interrupt(Cpu &local) {
    deactivate(local);
    tasks.acquire(scheduler_lock);
    placement.set_idle(1u << local.id(), false);
}

Resume sched::finish_interrupt(Cpu &local, arch::Frame &frame, SwitchLocks &locks) {
    auto *process = local.current ? local.current->process : nullptr;
    return reschedule(local, &frame, process, locks, Rotation::keep);
}

// Keep only the root residency during this short poll. No running
// thread, admission flag or object claim survives here. A revocation
// can drain the root even with local interrupts masked.
Resume sched::await_post(Cpu &local) {
    local.polls.add();
    constexpr unsigned poll_limit = 256;
    for (unsigned i = 0; i < poll_limit && !local.posted.pending(); ++i) {
        if (!(i % 8))
            cooperate(local);
        arch::relax();
    }
    local.admit();
    if (!local.ready.count()) {
        if (park_empty(local)) {
            arch::select_io({});
            deactivate(local);
            return Resume::idle();
        }
    } else {
        local.hits.add();
    }
    if (!local.changes.pending()) {
        auto &thread = local.take_ready();
        auto next = dispatch(&thread, local);
        if (local.active == &thread.process->space.residents()) {
            local.root_reuses.add();
            restore_thread(thread, local, Registers::saved);
            return next.activated();
        }
        deactivate(local);
        return next;
    }
    deactivate(local);
    TaskGuard state(scheduler_lock);
    reconsider_ready(local, state);
    local.admit();
    return dispatch(local.take(), local);
}

} // namespace kernel
