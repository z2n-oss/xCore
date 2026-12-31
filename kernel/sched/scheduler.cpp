#include "index/parking.hpp"
#include "admission.hpp"
#include "dispatch.hpp"
#include "clock.hpp"
#include "timer.hpp"
#include "scheduler.hpp"
#include "device/device.hpp"
#include "ipc/route.hpp"
#include "task/process.hpp"
#include "task/syscall.hpp"
#include "task/thread.hpp"
#include "words.hpp"
#include "arch/x86_64/instructions.hpp"

namespace kernel {
using namespace xc::abi;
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

// Local calls have no wait points and never walk user pointers. The active
// root stays published until the CPU can handle a revocation interrupt.
bool local_call(arch::Frame &frame, Thread &t, Cpu &local) {
    switch (Call(frame.rax)) {
    case Call::enter: {
        // Only this executing thread advances submitted and consumed.
        // A peer can publish directly to the CQ or set the inbox hint.
        // Changed indices always go through normal credit validation.
        const auto &q = t.queue;
        if (__atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE) != q.cq->submitted ||
            __atomic_load_n(&q.sq->consumed, __ATOMIC_ACQUIRE) != q.consumed ||
            t.process->endpoint.pending())
            return false;
        const bool ready = __atomic_load_n(&q.cq->tail, __ATOMIC_ACQUIRE) != q.consumed;
        const auto action = EventWait{frame.rdi != 0, frame.rsi}.decide(ready);
        if (action == EventAction::block)
            return false;
        frame.rax = result(status_of(action));
        break;
    }
    case Call::self:
        frame.rax = t.id;
        break;
    case Call::core:
        frame.rax = local.id();
        break;
    case Call::clock:
        frame.rax = now();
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
            t.thread_pointer = frame.rdi;
            restore_thread(t, local, Registers::live);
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

static Resume transfer(const Exchange &transaction, RouteClaims &claims, arch::Frame &frame,
                       Cpu &local) {
    auto &current = *local.current;
    const bool block = transaction.action == EventAction::block;
    if (block) {
        save(current, frame);
        current.block(Phase::event, frame.rsi);
        current.assigned = false;
    }
    auto assignment = Assignment::additional;
    if (transaction.wake)
        assignment = resume_peer(*transaction.wake, local,
                                 block ? Assignment::replace_local : Assignment::additional);
    // No shared mailbox or blocked thread is touched below this point.
    claims.reset();
    if (!block) {
        frame.rax = result(status_of(transaction.action));
        return Resume::resume_current(local, frame, local.collect_wakes());
    }
    return after_block(local, assignment, Idle::poll);
}

static Result<Resume> try_handoff(PendingBatch &batch, arch::Frame &frame, Cpu &local) {
    if (!batch.transferable())
        return std::unexpected(Status::unsupported);
    return participate(local, [&]() -> Result<Resume> {
        local.admit();
        if (local.changes.pending())
            return std::unexpected(Status::unsupported);
        RouteClaims claims;
        auto transaction = batch.try_route(claims, {frame.rdi != 0, frame.rsi});
        if (!transaction)
            return std::unexpected(transaction.error());
        return transfer(*transaction, claims, frame, local);
    });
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

static Resume transition(arch::Frame *frame, Cpu &local) {
    const auto address = frame->vector == 14 ? arch::fault_address() : 0;

    auto *current = local.current;
    const auto vector = frame->vector;
    if (vector == arch::tlb_vector) {
        if (local.active && local.active->evicting()) {
            deactivate(local);
            arch::end_interrupt();
            // Re-entry waits only on this root's VM lock. An independent
            // wake IPI still handles stops and ownership transfers.
            return current ? Resume::resume_current(local, *frame) : Resume::idle();
        }
        if (local.active)
            local.active->service(local.id());
        arch::end_interrupt();
        // A delayed IPI can also reach the idle loop. Resume by parking
        // again instead of returning past HLT on its kernel stack.
        return current ? Resume::ready(*frame) : Resume::idle();
    }
    if (vector == arch::wake_vector) {
        local.admit();
        // A posted slot pins its process. Only its owner can turn it into
        // a live register file. Stops and migrations need ordered handling.
        if (!local.changes.pending() &&
            (current || (local.ready.count() && !(placement.idle() & (1u << local.id()))))) {
            arch::end_interrupt();
            return current ? Resume::ready(*frame) : dispatch(local.take(), local);
        }
    }
    const bool syscall = current && vector == arch::syscall_vector && frame->rip < vm::user_end &&
                         frame->rsp < vm::user_end;
    if (syscall && local_call(*frame, *current, local))
        return Resume::ready(*frame);
    if (syscall && Call(frame->rax) == Call::sleep && frame->rdi)
        if (auto switched = try_sleep(*frame, local))
            return *switched;
    if (!(frame->cs & 3) && (frame->vector < 32 || current)) {
        log("kernel exception on CPU ");
        hex(local.id());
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
    const bool timer = vector == arch::timer_vector;
    const bool yielding = syscall && (Call(frame->rax) == Call::yield ||
                                      (Call(frame->rax) == Call::sleep && !frame->rdi));
    const bool rotating = timer || yielding;
    if (timer) {
        arch::end_interrupt();
        tick(local);
    }
    if (yielding)
        frame->rax = 0;
    // Drain before checking control messages. A cancellation for any
    // newly admitted slot must be observed before selecting that slot.
    if (rotating)
        local.admit();
    const bool expired = !timer || expire_local(local);
    // Donate at most one task per quantum when other CPUs go idle
    // after an earlier placement. Never inspect a peer's private FIFO.
    const bool balance = timer && current && local.ready.count() &&
                         (__atomic_load_n(&current->affinity, __ATOMIC_ACQUIRE) & placement.idle());
    if (rotating && !balance && expired && !local.changes.pending()) {
        if (current)
            return rotate(frame, local);
        if (!local.ready.count())
            return Resume::idle();
        (void)placement.claim(1u << local.id());
        return dispatch(local.take(), local);
    }

    if (syscall && (Call(frame->rax) == Call::wait_word || Call(frame->rax) == Call::wake_word))
        return handle_word(*frame, local);
    SwitchLocks locks;
    auto &state = locks.tasks;
    auto *p = current ? current->process : nullptr;
    if (rotating) {
        acquire_tasks(state);
        placement.set_idle(1u << local.id(), false);
        if (timer)
            expire(local);
    } else if (p && (syscall || vector == 14)) {
        if (syscall && Call(frame->rax) == Call::enter) {
            PendingBatch batch(*current);
            if (auto switched = try_handoff(batch, *frame, local))
                return *switched;
            frame->rax = result(batch.enter({frame->rdi != 0, frame->rsi}, state));
        } else if (!syscall || !handle_control(*current, *frame, state)) {
            // Queue once and service shootdowns while waiting. A full
            // eviction still drops the root before acknowledging.
            locks.enter_vm(*p, local);
            if (syscall)
                handle_syscall(*current, *frame, state);
            else if (!p->space.fault(address, frame->error)) {
                state.acquire(scheduler_lock);
                p->stop(state, -1, frame, address);
            }
        }

        return finish_call(local, *frame, *p, locks);
    } else {
        deactivate(local);
        state.acquire(scheduler_lock);
        placement.set_idle(1u << local.id(), false);
        if (vector >= arch::irq_base && vector < arch::irq_base + arch::irq_count) {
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
    return reschedule(local, frame, p, locks,
                      balance    ? Rotation::donate
                      : rotating ? Rotation::rotate
                                 : Rotation::keep);
}

// Keep only the root residency during this short poll. No running
// thread, admission flag or object claim survives here. A revocation
// can drain the root even with local interrupts masked.
static Resume await_post(Cpu &local) {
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

extern "C" [[noreturn]] void handle_trap(arch::Frame *frame) {
    if (frame->vector == 2)
        arch::halt();
    auto &local = Cpu::local();
    auto result = transition(frame, local);
    if (result.polling()) {
        result.notify();
        result = await_post(local);
    }
    result.resume(local);
}
} // namespace kernel
