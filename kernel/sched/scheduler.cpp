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
constinit index::Parking<arch::max_cpus> parking;

unsigned choose(const Thread &thread, Cpu &local) {
    const auto mask = u32(thread.affinity);
    if (!(mask & (mask - 1)))
        return __builtin_ctz(mask);
    // A client and its service usually alternate. Leave them on the
    // CPU that just sent the request unless it has a backlog.
    if (thread.phase == Phase::event && (mask & (1u << local.id())) &&
        Cpu::load_hint(local.id()) <= 1)
        return local.id();
    if (auto idle = parking.idle_target(mask))
        return __builtin_ctz(idle);
    auto best = unsigned(__builtin_ctz(mask));
    auto load = Cpu::load_hint(best);
    for (auto bits = mask & (mask - 1); load && bits; bits &= bits - 1) {
        const auto i = unsigned(__builtin_ctz(bits));
        if (const auto other = Cpu::load_hint(i); other < load) {
            load = other;
            best = i;
        }
    }
    return best;
}

// Every path publishes exactly one assignment. Once the post succeeds
// the receiver may immediately reuse the thread and all its links.
void publish(Thread &thread, Cpu &local, unsigned target, Assignment assignment) {
    if (thread.cpu != target) {
        thread.cpu = target;
        __atomic_store_n(&thread.queue.cq->thread.cpu, target, __ATOMIC_RELEASE);
    }
    thread.assigned = true;
    thread.phase = Phase::scheduled;
    if (local.id() == target) {
        if (assignment == Assignment::additional)
            local.arrive();
        local.enqueue(thread);
        return;
    }
    Cpu::post(target, thread);
    local.notifications |= parking.claim(target);
}

void assign(Thread &thread, Cpu &local) {
    publish(thread, local, choose(thread, local), Assignment::additional);
}

void unassign(Thread &thread, Process &process, Cpu &local) {
    if (!thread.assigned)
        panic("missing CPU assignment");
    local.changes.erase(thread);
    thread.assigned = false;
    if (process.life == Life::stopping) {
        if (!process.departures)
            panic("unexpected CPU departure");
        --process.departures;
    }
    local.depart();
}

// A local rotation changes neither ownership nor the runnable set.
// No shared lock, remote counter, or CR3 write is needed for siblings.
Resume rotate(arch::Frame *frame, Cpu &local) {
    auto &old = *local.current;
    auto *next = local.take();
    if (!next)
        return Resume::resume_current(local, *frame);
    save(old, *frame);
    local.enqueue(old);
    local.current = next;
    local.switches.add();
    if (next->process == old.process && local.active) {
        restore_thread(*next);
        return Resume::ready(next->frame);
    }
    deactivate(local);
    return Resume::switch_to(*next);
}

// Process stop and affinity changes at the owner. The running thread
// is handled separately since its live state can still be in registers.
void reconsider_ready(Cpu &local, TaskGuard &state) {
    // Reaping a process may drop the writer ticket. Detach only the
    // current request, then admit any posts published during that gap
    // before interpreting the shared links as FIFO membership.
    while (auto *thread = local.changes.take()) {
        if (thread == local.current)
            continue;
        local.admit();
        auto &p = *thread->process;
        // A ready thread pins its process. Control of other CPUs does
        // not freeze posters, so protect this owner before moving it.
        state.cover(Owner{p});
        if (p.life == Life::running && (thread->affinity & (1ull << local.id())))
            continue;
        if (!local.ready.erase(*thread))
            panic("control request without an assignment");
        unassign(*thread, p, local);
        if (p.life == Life::running)
            assign(*thread, local);
        else if (!p.departures)
            p.reclaim(state);
    }
}

Resume dispatch(Thread &next, Cpu &local) {
    local.current = &next;
    local.switches.add();
    return Resume::switch_to(next, local.collect_wakes());
}

// A writer ticket can coexist with unrelated remote posters. Even
// ordered dispatch must mark idle before its last admission and check.
bool park_empty(Cpu &local) {
    return parking.park(local.id(), [&] {
        local.admit();
        return !local.ready.count() && !local.changes.pending();
    });
}

Resume parked(Cpu &local) {
    local.current = nullptr;
    arch::select_io({});
    deactivate(local);
    return Resume::idle(local.collect_wakes());
}
} // namespace

void reconsider(Thread &thread) {
    Cpu::reconsider(thread.cpu, thread);
}

void make_ready(Thread &thread) {
    assign(thread, Cpu::local());
}

void sched::ready_local(Thread &thread, Cpu &local) {
    publish(thread, local, local.id(), Assignment::additional);
}

Assignment sched::resume_peer(Thread &peer, Cpu &local, Assignment requested) {
    const bool ipc = peer.phase == Phase::event;
    peer.detach();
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

Resume sched::after_block(Cpu &local, Assignment assignment, Idle idle, u64 live_id) {
    if (assignment == Assignment::additional) {
        local.depart();
        local.current = nullptr;
        local.admit();
        if (!local.ready.count()) {
            if (idle == Idle::poll)
                return Resume::poll(local.collect_wakes(), live_id);
            if (park_empty(local))
                return parked(local);
        }
    }
    auto *next = local.dispatch_after_wait();
    if (!next)
        return Resume::poll(local.collect_wakes());
    const auto wakes = local.collect_wakes();
    Guard destination;
    if (local.active == &next->process->space.residents()) {
        restore_thread(*next);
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
                        (rotation == Rotation::donate && parking.idle_target(current->affinity)))) {
            local.current = nullptr;
            unassign(*current, *p, local);
            const bool retiring = current->phase == Phase::retiring;
            if (retiring)
                current->retire();
            if (p->life == Life::stopping) {
                deactivate(local);
                memory.reset();
                if (!p->departures)
                    p->reclaim(state);
                p = nullptr;
            } else if (!retiring && current->phase != Phase::exited) {
                save(*current, *frame);
                if (current->phase == Phase::scheduled)
                    assign(*current, local);
            }
            // This CPU has relinquished the slot. Reconsidering the
            // queue can now recycle it before the next iteration.
            current = nullptr;
        }
        local.admit();
        if (!current && !local.ready.count() && park_empty(local))
            return parked(local);
        if (!local.changes.pending())
            break;
        // Never retain an unassigned root or its guard while reaping
        // another process, which can allow a slot to be recycled.
        deactivate(local);
        if (!current) {
            memory.reset();
            p = nullptr;
        }
        reconsider_ready(local, state);
    }

    if (current) {
        if (rotation == Rotation::keep || !local.ready.count())
            return keep_current(local, *frame, locks);
        save(*current, *frame);
        local.enqueue(*current);
    }
    auto &next = local.take_ready();
    const auto handoff = dispatch(next, local);
    if (p && next.process == p && (memory || local.active)) {
        state.reset();
        if (memory)
            activate(next, local, Registers::saved);
        else
            restore_thread(next);
        return handoff.activated();
    }
    if (local.active) {
        Guard destination;
        // No blocking VM acquisition under scheduler state. A direct root
        // switch also retires the unassigned caller's final residency bit.
        if (destination.try_acquire(next.process->vm_lock)) {
            select_root(*next.process, local);
            memory.reset();
            state.reset();
            activate(next, local, Registers::saved);
            return handoff.activated();
        }
    }
    deactivate(local);
    return handoff;
}

// No current thread, guard or admission survives into this entry.
Resume ordered_idle(Cpu &local) {
    SwitchLocks locks;
    locks.enter_interrupt(local);
    if (local.current)
        panic("idle entry with live thread");
    return reschedule(local, nullptr, nullptr, locks, Rotation::keep);
}
} // namespace

[[noreturn]] void enter_scheduler() {
    auto &local = Cpu::local();
    ordered_idle(local).resume(local);
}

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
    if (!local.ready.count() || parking.parked(local.id()))
        return std::unexpected(Status::busy);
    return dispatch(local.take_ready(), local);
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
                         parking.idle_target(__atomic_load_n(&current->affinity, __ATOMIC_ACQUIRE));
    if (!current && expired && !local.ready.count() && park_empty(local))
        return parked(local);
    if (!balance && expired && !local.changes.pending()) {
        if (current)
            return rotate(&frame, local);
        parking.activate(local.id());
        return dispatch(local.take_ready(), local);
    }
    SwitchLocks locks;
    locks.tasks.acquire(scheduler_lock, current ? Owner{*current->process} : Owner{});
    parking.activate(local.id());
    if (timer)
        expire(local, locks.tasks);
    return reschedule(local, &frame, current ? current->process : nullptr, locks,
                      balance ? Rotation::donate : Rotation::rotate);
}

void sched::SwitchLocks::enter_interrupt(Cpu &local) {
    deactivate(local);
    tasks.acquire(scheduler_lock, local.current ? Owner{*local.current->process} : Owner{});
    parking.activate(local.id());
}

Resume sched::finish_interrupt(Cpu &local, arch::Frame &frame, SwitchLocks &locks) {
    auto *process = local.current ? local.current->process : nullptr;
    return reschedule(local, &frame, process, locks, Rotation::keep);
}

// Keep only the root residency during this short poll. No running
// thread, admission flag or object claim survives here. A revocation
// can drain the root even with local interrupts masked.
Resume sched::await_post(Cpu &local, u64 live_id) {
    if (local.changes.pending())
        return ordered_idle(local);
    local.polls.add();
    constexpr unsigned poll_limit = 256;
    for (unsigned i = 0; i < poll_limit && !local.posted.pending(); ++i) {
        if (!(i % 8))
            cooperate(local);
        arch::relax();
    }
    local.admit();
    if (!local.ready.count()) {
        if (park_empty(local))
            return parked(local);
    } else {
        local.hits.add();
    }
    if (auto *thread = local.dispatch_after_wait()) {
        auto next = Resume::switch_to(*thread, local.collect_wakes());
        if (local.active == &thread->process->space.residents()) {
            local.root_reuses.add();
            // The kernel has not used the user FPU or FS during this poll.
            // If the same thread ran elsewhere, its last save names that CPU.
            if (thread->id != live_id || thread->saved_on != local.id())
                restore_thread(*thread);
            return next.activated();
        }
        deactivate(local);
        return next;
    }
    return ordered_idle(local);
}

} // namespace kernel
