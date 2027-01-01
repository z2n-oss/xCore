#include "dispatch.hpp"
#include "timer.hpp"
#include "scheduler.hpp"
#include "task/process.hpp"
#include "task/thread.hpp"
#include "task/syscall.hpp"
#include "arch/x86_64/instructions.hpp"

namespace kernel {
using namespace sched;

namespace {
unsigned idle_target(const Affinity &eligible) {
    return eligible.first_if([](unsigned cpu) { return Cpu::parked(cpu); });
}

unsigned choose(const Thread &thread, Cpu &local) {
    const auto &eligible = thread.affinity;
    if (const auto single = eligible.only(); single != Affinity::none)
        return single;
    // A client and its service usually alternate. Leave them on the
    // CPU that just sent the request unless it has a backlog.
    if (thread.phase == Phase::event && eligible.contains(local.id()) &&
        Cpu::load_hint(local.id()) <= 1)
        return local.id();
    // Pressure already includes pending posts. A zero is sufficient.
    auto best = Affinity::none;
    u64 load = ~u64{};
    eligible.first_if([&](unsigned cpu) {
        if (const auto other = Cpu::load_hint(cpu); other < load) {
            load = other;
            best = cpu;
        }
        return load == 0;
    });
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
    local.wake_parked(target);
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

Resume resume_selected(Thread &next, Cpu &local) {
    Guard destination;
    if (local.active == &next.process->space.residents()) {
        restore_thread(next);
        return Resume::ready(next.frame);
    }
    if (destination.try_acquire(next.process->vm_lock)) {
        activate(next, local, Registers::saved);
        return Resume::ready(next.frame);
    }
    deactivate(local);
    return Resume::switch_to(next);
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
    return resume_selected(*next, local);
}

// A ready assignment pins its process. Only its CPU may remove it.
// A racing repost is withdrawn under the gate before migration.
bool retain(Thread &thread, Cpu &local, TaskGuard &state) {
    auto &p = *thread.process;
    state.acquire(Owner{p});
    if (p.life == Life::running && thread.affinity.contains(local.id()))
        return true;
    if (!local.ready.erase(thread))
        panic("control request without an assignment");
    unassign(thread, p, local);
    if (p.life == Life::running)
        assign(thread, local);
    else if (!p.departures)
        p.reclaim(state);
    return false;
}

void reconsider_ready(Cpu &local, TaskGuard &state) {
    // Process at most the initial backlog. A new post sends its own
    // notification. Recheck the selected assignment before dispatch.
    for (auto left = local.changes.count(); left; --left) {
        auto *thread = local.changes.take();
        if (!thread)
            break;
        if (thread == local.current)
            continue;
        local.admit();
        retain(*thread, local, state);
    }
}

Resume dispatch(Thread &next, Cpu &local) {
    local.current = &next;
    local.switches.add();
    return Resume::switch_to(next);
}

// Mark idle before the final rescan so a racing post cannot miss a wake.
bool park_empty(Cpu &local) {
    return local.parking.park([&] {
        local.admit();
        return !local.ready.count() && !local.changes.pending();
    });
}

Resume parked(Cpu &local) {
    local.current = nullptr;
    arch::select_io({});
    deactivate(local);
    return Resume::idle();
}
} // namespace

// The running CPU owns this mask while process control is excluded.
// Save the complete context before transferring the existing assignment.
// A pending control post must be withdrawn by the ordered path first.
Result<Resume> sched::try_affinity(Cpu &local, arch::Frame &frame) {
    auto &self = *local.current;
    auto &process = *self.process;
    auto pin = process.gate->enter(local.id());
    if (!pin || local.changes.pending() || process.life != Life::running)
        return std::unexpected(Status::busy);
    const auto status = select_affinity(self, self, frame.rdx, frame.rsi);
    frame.rax = result(status);
    if (status != Status::ok || self.affinity.contains(local.id()))
        return Resume::ready(frame);
    save(self, frame);
    local.current = nullptr;
    assign(self, local);
    pin.reset();
    return after_block(local, Assignment::additional, Idle::poll);
}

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
        peer.affinity.contains(local.id()))
        target = local.id();
    else if (!peer.affinity.contains(target))
        target = peer.affinity.first();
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
                return Resume::poll(live_id);
            if (park_empty(local))
                return parked(local);
        }
    }
    auto *next = local.dispatch_after_wait();
    if (!next)
        return Resume::poll();
    return resume_selected(*next, local);
}

namespace {
enum class Rotation : u8 { keep, rotate, donate };

bool runnable(const Thread &thread, const Process &process, const Cpu &local) {
    return process.life == Life::running && thread.phase == Phase::scheduled &&
           thread.affinity.contains(local.id());
}

Resume keep_current(Cpu &local, arch::Frame &frame, SwitchLocks &locks) {
    locks.tasks.reset();
    if (locks.memory)
        activate(*local.current, local);
    // Re-entry needs the VM lock. An unchanged active root is already
    // counted by every competing invalidation.
    return Resume::resume_current(local, frame);
}

// Ordered entry only. The pre-call owner is pinned by the assignment even
// if an exit has already detached the thread from the process table.
Resume reschedule(Cpu &local, arch::Frame *frame, Process *p, SwitchLocks &locks,
                  Rotation rotation) {
    auto &[state, memory] = locks;
    auto *current = local.current;
    // A slot stays assigned across temporary lock drops in the syscall.
    // Complete migration only after saving the live register file. Reap
    // can drop the gate, so recheck the caller after processing control.
    const auto reconsider_current = [&] {
        if (current)
            state.acquire(Owner{*p});
        if (current &&
            (!runnable(*current, *p, local) ||
             (rotation == Rotation::donate && idle_target(current->affinity) != Affinity::none))) {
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
    };
    const auto release_context = [&] {
        // An unrelated request can recycle an unassigned process. Do
        // not carry its root, VM guard or borrowed pointer into that work.
        deactivate(local);
        memory.reset();
        state.reset();
        if (!current)
            p = nullptr;
    };
    reconsider_current();
    local.admit();
    if (local.changes.pending()) {
        release_context();
        reconsider_ready(local, state);
        reconsider_current();
    }

    if (current) {
        if (rotation == Rotation::keep || !local.ready.count())
            return keep_current(local, *frame, locks);
        save(*current, *frame);
        local.enqueue(*current);
        local.current = current = nullptr;
    }
    for (;;) {
        if (!local.ready.count() && park_empty(local))
            return parked(local);
        if (!local.changes.pending())
            break;
        // New requests cannot extend the old batch. Only an ineligible
        // FIFO head can force another selection before returning to user.
        release_context();
        if (auto *head = local.ready.first(); head && retain(*head, local, state))
            break;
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
        // No blocking VM acquisition under a process gate. A direct root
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
    const auto next = ordered_idle(local);
    resume_timer(local);
    next.resume(local);
}

Resume sched::finish_call(Cpu &local, arch::Frame &frame, Process &process, SwitchLocks &locks) {
    // A private VM operation has no scheduling side effects. A stop or
    // remote affinity change sends an IPI to this pinned thread.
    if (locks.tasks && !locks.tasks.contains(Owner{process}))
        locks.tasks.acquire(Owner{process});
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
        return Resume::resume_current(local, frame);
    if (!local.ready.count() || local.parking.parked())
        return std::unexpected(Status::busy);
    return dispatch(local.take_ready(), local);
}

Resume sched::end_slice(Cpu &local, arch::Frame &frame, SliceEnd cause, u64 time) {
    // Drain before checking control messages. A cancellation for any
    // newly admitted slot must be observed before selecting that slot.
    auto *current = local.current;
    const bool timer = cause != SliceEnd::yield;
    local.admit();
    const auto before = local.ready.count();
    const bool expired = !timer || expire_local(local, time);
    const auto take_turn = [&] {
        if (cause == SliceEnd::deadline && local.ready.count() <= before)
            return false;
        if (current && timer)
            local.preemptions.add();
        return true;
    };
    // Donate at most one task per quantum. Only the owner sees its FIFO.
    const bool balance = cause == SliceEnd::timer && current && local.ready.count() &&
                         idle_target(current->affinity) != Affinity::none;
    if (!current && expired && !local.ready.count() && park_empty(local))
        return parked(local);
    if (!balance && expired && !local.changes.pending()) {
        if (current)
            return take_turn() ? rotate(&frame, local) : Resume::resume_current(local, frame);
        local.parking.activate();
        return dispatch(local.take_ready(), local);
    }
    SwitchLocks locks;
    local.parking.activate();
    if (timer)
        expire(local, locks.tasks, time);
    return reschedule(local, &frame, current ? current->process : nullptr, locks,
                      !take_turn() ? Rotation::keep
                      : balance    ? Rotation::donate
                                   : Rotation::rotate);
}

void sched::SwitchLocks::enter_interrupt(Cpu &local) {
    deactivate(local);
    local.parking.activate();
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
        auto next = Resume::switch_to(*thread);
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
