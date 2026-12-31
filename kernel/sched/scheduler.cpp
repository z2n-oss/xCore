#include "index/parking.hpp"
#include "cpu.hpp"
#include "clock.hpp"
#include "scheduler.hpp"
#include "device/device.hpp"
#include "diag/stats.hpp"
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

constinit WordBucket words[Word::buckets];

u32 user_peak;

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

void restore_thread(Thread &thread, Cpu &local, bool switching) {
    if (switching)
        thread.fpu.load();
    if (switching || local.fs_base != thread.thread_pointer) {
        local.fs_base = thread.thread_pointer;
        arch::write_msr(0xc0000100, local.fs_base);
    }
}

void activate(Thread &thread, Cpu &local, bool switching = false) {
    auto &p = *thread.process;
    restore_thread(thread, local, switching);
    arch::select_io(p.devices.io);
    select_root(p, local);
}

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

void place(Thread &thread, unsigned target) {
    if (thread.cpu != target) {
        thread.cpu = target;
        __atomic_store_n(&thread.queue.cq->thread.cpu, target, __ATOMIC_RELEASE);
    }
}

void assign(Thread &thread, Cpu &local) {
    const auto target = choose(thread, local);
    const auto slot = unsigned(&thread - threads);
    placement.arrive(target, local.id());
    thread.assigned = true;
    thread.phase = Phase::scheduled;
    place(thread, target);
    if (local.id() == target) {
        local.enqueue(slot);
        return;
    }
    Cpu::post(target, slot);
    local.notifications |= placement.claim(1u << target);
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

struct Return {
    arch::Frame *frame{};
    Thread *selected{};
    bool switching{};
    u32 wakes{};
    bool polling{};

    [[noreturn]] void resume() const {
        if (wakes)
            arch::notify_peers(wakes, arch::wake_vector);
        if (!frame)
            arch::idle();
        if (selected) {
            // No scheduler lock is held while acquiring a VM lock.
            Guard memory(selected->process->vm_lock);
            activate(*selected, Cpu::local(), switching);
        }
        if (frame->can_sysret())
            arch::resume_call(frame);
        arch::resume_user(frame);
    }
};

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
            t.thread_pointer = local.fs_base = frame.rdi;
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

void tick(Cpu &local) {
    local.ticks.add();
    if (local.current)
        local.preemptions.add();
    if (!local.id())
        __atomic_store_n(&clock_page->uptime_ms, now() + arch::tick_ms, __ATOMIC_RELEASE);
}

void cooperate(Cpu &local) {
    if (local.active) {
        if (local.active->evicting())
            deactivate(local);
        else
            local.active->service(local.id());
    }
}

// Never wait with a claim or admission slot held. Keep servicing any
// in-flight TLB invalidation while the control path closes the domain.
template <class F> auto participate(Cpu &local, F operation) -> decltype(operation()) {
    unsigned conflicts = 0;
    for (unsigned attempt = 0; attempt < 512; ++attempt) {
        if (attempt) {
            cooperate(local);
            arch::relax();
        }
        TaskLock::Domain::Participant participant(scheduler_lock.domain, local.id());
        if (!participant)
            continue;
        auto outcome = operation();
        if (outcome || outcome.error() != Status::busy || ++conflicts == 32)
            return outcome;
    }
    return std::unexpected(Status::busy);
}

// Only the arming CPU edits its tree. A remote wake clears the ownership
// tag under scheduler state. A new wait on the same CPU replaces the slot.
// At most one stale leaf per CPU and slot can survive migration.
void expire(Cpu &local) {
    const auto time = now();
    auto &timers = local.timers;
    for (;;) {
        const auto slot = timers.expired(time);
        if (slot == max_threads)
            return;
        timers.erase(slot);
        auto &t = threads[slot];
        const auto wait = t.phase.read();
        if (wait.owner == local.id()) {
            t.phase = wait.reason;
            t.unblock(wait.reason == Phase::sleep ? 0 : result(Status::timeout));
        }
    }
}

// The tree belongs to the arming CPU. A stale leaf can still refer to
// a migrated, reaped or reused slot, so check publication under the gate
// before claiming any wait state. Bound the work per admission.
bool expire_local(Cpu &local) {
    const auto time = now();
    const auto batch = [&]() -> Result<> {
        for (unsigned n = 0; n < 8; ++n) {
            const auto slot = local.timers.expired(time);
            if (slot == max_threads)
                return {};
            auto &thread = threads[slot];
            auto *p = thread.process;
            if (!p || p->life != Life::running || !p->members.contains(slot)) {
                local.timers.erase(slot);
                continue;
            }
            const auto wait = thread.phase.read();
            if (wait.owner != local.id()) {
                local.timers.erase(slot);
                continue;
            }
            if (!(thread.affinity & (1ull << local.id())))
                return std::unexpected(Status::unsupported);
            Claim claim;
            if (wait.reason == Phase::event || wait.reason == Phase::word) {
                auto &lock =
                    wait.reason == Phase::event ? p->endpoint.lock : words[wait.bucket].lock;
                if (!claim.try_acquire(lock))
                    return std::unexpected(Status::busy);
                // A remote wake may have won before the claim. Only
                // this CPU can rearm a deadline with this owner tag.
                if (thread.phase.read().owner != local.id()) {
                    local.timers.erase(slot);
                    continue;
                }
                thread.detach();
                thread.frame.rax = result(Status::timeout);
            } else if (wait.reason == Phase::sleep) {
                local.timers.erase(slot);
                thread.frame.rax = 0;
            } else {
                return std::unexpected(Status::unsupported);
            }
            thread.phase = Phase::scheduled;
            thread.assigned = true;
            placement.arrive(local.id(), local.id());
            local.enqueue(slot);
        }
        return {};
    };
    while (local.timers.earliest() <= time)
        if (!participate(local, batch))
            return false;
    return true;
}

void save(Thread &thread, const arch::Frame &frame) {
    thread.frame = frame;
    thread.fpu.save();
}

// A local rotation changes neither ownership nor the runnable set.
// No shared lock, remote counter, or CR3 write is needed for siblings.
Return rotate(arch::Frame *frame, Cpu &local) {
    auto &old = *local.current;
    auto *next = local.take();
    if (!next)
        return {frame, local.active ? nullptr : &old};
    save(old, *frame);
    local.enqueue(&old - threads);
    local.current = next;
    local.switches.add();
    if (next->process == old.process && local.active) {
        restore_thread(*next, local, true);
        return {&next->frame};
    }
    deactivate(local);
    return {&next->frame, next, true};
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

Return dispatch(Thread *next, Cpu &local) {
    local.current = next;
    if (!next) {
        placement.set_idle(1u << local.id(), true);
        arch::select_io({});
        return {nullptr, nullptr, false, local.collect_wakes()};
    }
    local.switches.add();
    return {&next->frame, next, true, local.collect_wakes()};
}
} // namespace

u32 peak_users() {
    return __atomic_load_n(&user_peak, __ATOMIC_RELAXED);
}

void vm::Residency::revoke() {
    advance();
    auto pending = readers();
    if (!pending)
        return;
    auto &local = Cpu::local();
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

void acquire_tasks(TaskGuard &state) {
    // No VM lock is held. Cooperate with a concurrent invalidation even
    // when its initiator is holding scheduling state and IF is clear.
    auto &local = Cpu::local();
    state.acquire(scheduler_lock, [&] { cooperate(local); });
}

void reconsider(Thread &thread) {
    Cpu::reconsider(thread.cpu, &thread - threads);
}

void make_ready(Thread &thread) {
    assign(thread, Cpu::local());
}

void Thread::detach() {
    const auto slot = this - threads;
    if (wait_queue) {
        wait_queue->erase(*this);
        wait_queue = nullptr;
    }
    if (phase == Phase::word)
        process->word_waits.erase(slot);
    if (waiting_for) {
        waiting_for->waiter = nullptr;
        waiting_for = nullptr;
    }
    const auto wait = phase.read();
    auto &local = Cpu::local();
    if (wait.owner == local.id())
        local.timers.erase(slot);
    if (wait.owner != arch::max_cpus)
        phase = wait.reason;
}

void Thread::unblock(i64 value) {
    detach();
    if (process->life == Life::running) {
        frame.rax = value;
        make_ready(*this);
    }
}

void Thread::block(Phase reason, u64 timeout, unsigned bucket) {
    const auto slot = this - threads;
    if (reason == Phase::word) {
        wait_queue = &words[bucket].waiters;
        if (!process->word_waits.post(slot))
            panic("duplicate word wait");
    }
    // With every credit already reserved, only a response can wake us.
    if (reason == Phase::event && queue.room())
        wait_queue = &process->endpoint.receivers;
    if (wait_queue)
        wait_queue->push(*this);
    const auto start = now();
    unsigned owner = arch::max_cpus;
    if (timeout < forever - start) {
        auto &local = Cpu::local();
        owner = local.id();
        local.timers.set(slot, start + timeout);
    }
    phase.publish(reason, owner, bucket);
}

[[noreturn]] void enter_scheduler() {
    Return start;
    {
        TaskGuard guard(scheduler_lock);
        auto &local = Cpu::local();
        reconsider_ready(local, guard);
        local.admit();
        start = dispatch(local.take(), local);
    }
    start.resume();
}

// Publish a complete slot only after detaching its deadline and restoring
// the saved result. A peer can dispatch immediately after the release.
static unsigned resume_peer(Thread &peer, Cpu &local, bool replacing) {
    const bool ipc = peer.phase == Phase::event;
    peer.detach();
    peer.frame.rax = 0;
    peer.phase = Phase::scheduled;
    peer.assigned = true;
    if (replacing && !local.ready.count() && (peer.affinity & (1ull << local.id())))
        place(peer, local.id());
    else if (!(peer.affinity & (1ull << peer.cpu)))
        place(peer, __builtin_ctzll(peer.affinity));
    const auto target = peer.cpu;
    if (!replacing || target != local.id())
        placement.arrive(target, local.id());
    if (target == local.id()) {
        if (ipc)
            local.local_wakes.add();
        local.enqueue(&peer - threads);
    } else {
        if (ipc)
            local.remote_wakes.add();
        Cpu::post(target, &peer - threads);
        local.notifications |= placement.claim(1u << target);
    }
    return target;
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

static Return after_block(Cpu &local, bool replaced, bool poll) {
    if (!replaced) {
        placement.depart(local.id());
        local.admit();
        if (!local.ready.count() && (poll || park_empty(local))) {
            local.current = nullptr;
            if (!poll) {
                arch::select_io({});
                deactivate(local);
            }
            // Release every claim and send outgoing wakeups before polling.
            return {nullptr, nullptr, false, local.collect_wakes(), poll};
        }
    }
    auto *next = &local.take_ready();
    local.current = next;
    local.switches.add();
    const auto wakes = local.collect_wakes();
    Guard destination;
    if (local.active == &next->process->space.residents()) {
        restore_thread(*next, local, true);
        return {&next->frame, nullptr, false, wakes};
    }
    if (destination.try_acquire(next->process->vm_lock)) {
        activate(*next, local, true);
        return {&next->frame, nullptr, false, wakes};
    }
    deactivate(local);
    return {&next->frame, next, true, wakes};
}

static Result<Return> try_sleep(arch::Frame &frame, Cpu &local) {
    auto &current = *local.current;
    return participate(local, [&]() -> Result<Return> {
        local.admit();
        auto &process = *current.process;
        if (local.changes.pending() || process.life != Life::running)
            return std::unexpected(Status::unsupported);
        save(current, frame);
        current.block(Phase::sleep, frame.rdi);
        current.assigned = false;
        return after_block(local, false, false);
    });
}

// A word bucket serializes the final value check, insertion, wake and
// expiry across every alias. The control path drains all claims before
// cancellation. A wake only needs the word, never the target's VM lock.
static Result<Return> try_word(arch::Frame &frame, Cpu &local, Guard &memory,
                               const Word *resolved = nullptr) {
    auto &caller = *local.current;
    auto &p = *caller.process;
    return participate(local, [&]() -> Result<Return> {
        if (local.changes.pending() || p.life != Life::running ||
            (!resolved && local.active != &p.space.residents()))
            return std::unexpected(Status::unsupported);
        const auto word = resolved ? *resolved : local.word_cache.lookup(p, frame.rdi);
        if (!resolved && !word.pa)
            return std::unexpected(Status::unsupported);
        const auto key = word.bucket(p);
        auto &bucket = words[key];
        Claim claim;
        if (!claim.try_acquire(bucket.lock))
            return std::unexpected(Status::busy);
        (resolved ? local.word_resolved : local.word_cached).add();
        if (Call(frame.rax) == Call::wake_word) {
            frame.rax = bucket.wake(word, p, frame.rsi,
                                    [&](Thread &peer) { resume_peer(peer, local, false); });
        } else if (!word.matches(u32(frame.rsi))) {
            frame.rax = result(Status::conflict);
        } else if (!frame.rdx) {
            frame.rax = result(Status::timeout);
        } else {
            save(caller, frame);
            caller.word_va = word.va;
            caller.word_pa = word.key();
            caller.block(Phase::word, frame.rdx, key);
            caller.assigned = false;
            claim.reset();
            memory.reset();
            return after_block(local, false, true);
        }
        return Return{&frame, local.active ? nullptr : &caller, false, local.collect_wakes()};
    });
}

// Reuse the validated translation when a control operation or prolonged
// contention requires ordered delivery. The caller still owns the VM lock.
static i64 ordered_word(const Word &word, Thread &caller, const arch::Frame &frame,
                        TaskGuard &state) {
    auto &p = *caller.process;
    state.acquire(scheduler_lock);
    if (p.life != Life::running)
        return result(Status::cancelled);
    const auto key = word.bucket(p);
    if (Call(frame.rax) == Call::wake_word)
        return words[key].wake(word, p, frame.rsi, [](Thread &t) { t.unblock(0); });
    if (!word.matches(u32(frame.rsi)))
        return result(Status::conflict);
    if (!frame.rdx)
        return result(Status::timeout);
    caller.word_va = word.va;
    caller.word_pa = word.key();
    caller.block(Phase::word, frame.rdx, key);
    return 0;
}

static Return transfer(const Exchange &transaction, RouteClaims &claims, arch::Frame &frame,
                       Cpu &local) {
    auto &current = *local.current;
    if (transaction.block) {
        save(current, frame);
        current.block(Phase::event, frame.rsi);
        current.assigned = false;
    }
    const auto target = transaction.wake ? resume_peer(*transaction.wake, local, transaction.block)
                                         : arch::max_cpus;
    // No shared mailbox or blocked thread is touched below this point.
    claims.reset();
    if (!transaction.block) {
        frame.rax = result(transaction.status);
        return {&frame, local.active ? nullptr : &current, false, local.collect_wakes()};
    }
    return after_block(local, target == local.id(), true);
}

static Result<Return> try_handoff(PendingBatch &batch, arch::Frame &frame, Cpu &local) {
    if (!batch.transferable())
        return std::unexpected(Status::unsupported);
    return participate(local, [&]() -> Result<Return> {
        local.admit();
        if (local.changes.pending())
            return std::unexpected(Status::unsupported);
        RouteClaims claims;
        auto transaction = batch.try_route(claims, frame.rdi != 0, frame.rsi);
        if (!transaction)
            return std::unexpected(transaction.error());
        return transfer(*transaction, claims, frame, local);
    });
}

static Return transition(arch::Frame *frame) {
    if (frame->vector == 2)
        arch::halt();
    const auto address = frame->vector == 14 ? arch::fault_address() : 0;
    auto &local = Cpu::local();

    auto *current = local.current;
    const auto vector = frame->vector;
    if (vector == arch::tlb_vector) {
        if (local.active && local.active->evicting()) {
            deactivate(local);
            arch::end_interrupt();
            // Re-entry waits only on this root's VM lock. An independent
            // wake IPI still handles stops and ownership transfers.
            return {frame, current};
        }
        if (local.active)
            local.active->service(local.id());
        arch::end_interrupt();
        // A delayed IPI can also reach the idle loop. Resume by parking
        // again instead of returning past HLT on its kernel stack.
        return {current ? frame : nullptr};
    }
    if (vector == arch::wake_vector) {
        local.admit();
        // A posted slot pins its process. Only its owner can turn it into
        // a live register file. Stops and migrations need ordered handling.
        if (!local.changes.pending() &&
            (current || (local.ready.count() && !(placement.idle() & (1u << local.id()))))) {
            arch::end_interrupt();
            return current ? Return{frame} : dispatch(local.take(), local);
        }
    }
    const bool syscall = current && vector == arch::syscall_vector && frame->rip < vm::user_end &&
                         frame->rsp < vm::user_end;
    if (syscall && local_call(*frame, *current, local))
        return {frame};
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
    const bool expired = !timer || local.timers.earliest() > now() || expire_local(local);
    // Donate at most one task per quantum when other CPUs go idle
    // after an earlier placement. Never inspect a peer's private FIFO.
    const bool balance = timer && current && local.ready.count() &&
                         (__atomic_load_n(&current->affinity, __ATOMIC_ACQUIRE) & placement.idle());
    if (rotating && !balance && expired && !local.changes.pending()) {
        if (current)
            return rotate(frame, local);
        if (!local.ready.count())
            return {};
        (void)placement.claim(1u << local.id());
        return dispatch(local.take(), local);
    }

    TaskGuard state;
    Guard memory;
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
            frame->rax = batch.enter(frame->rdi != 0, frame->rsi, state);
        } else if (syscall &&
                   (Call(frame->rax) == Call::wait_word || Call(frame->rax) == Call::wake_word)) {
            const bool waiting = Call(frame->rax) == Call::wait_word;
            if (frame->rdi % sizeof(u32) || (!waiting && !frame->rsi)) {
                frame->rax = result(Status::invalid);
                return {frame};
            }
            // A racing private handoff often completes before insertion.
            // Poll a resident translation before taking any claim. With IF
            // masked there is no acknowledgment or root change in this loop.
            if (waiting && frame->rdx && !local.ready.count() &&
                local.active == &p->space.residents()) {
                const auto candidate = local.word_cache.lookup(*p, frame->rdi);
                if (candidate.pa && !candidate.shared) {
                    for (unsigned n = 0; n < 8; ++n) {
                        if (!candidate.matches(u32(frame->rsi))) {
                            local.word_early.add();
                            frame->rax = result(Status::conflict);
                            return {frame};
                        }
                        arch::relax();
                    }
                }
            }
            if (auto action = try_word(*frame, local, memory))
                return *action;
            memory.acquire(p->vm_lock, [&] { cooperate(local); });
            const auto word = Word::resolve(*p, frame->rdi, waiting);
            if (!word) {
                frame->rax = result(word.error());
            } else {
                local.word_cache.remember(*p, *word);
                if (auto action = try_word(*frame, local, memory, &*word))
                    return *action;
                local.word_ordered.add();
                frame->rax = ordered_word(*word, *current, *frame, state);
            }
        } else if (!syscall || !handle_control(*current, *frame, state)) {
            // Queue once and service shootdowns while waiting. A full
            // eviction still drops the root before acknowledging.
            memory.acquire(p->vm_lock, [&] { cooperate(local); });
            if (syscall)
                handle_syscall(*current, *frame, state);
            else if (!p->space.fault(address, frame->error)) {
                state.acquire(scheduler_lock);
                p->stop(state, -1, frame, address);
            }
        }

        // A private VM operation has no scheduling side effects. A stop
        // or remote affinity change sends an IPI to this pinned thread.
        if (!state ||
            (!local.changes.pending() && p->life == Life::running &&
             current->phase == Phase::scheduled && (current->affinity & (1ull << local.id())))) {
            const auto wakes = local.collect_wakes();
            state.reset();
            if (memory)
                activate(*current, local);
            // Only re-entry needs the VM lock. An unchanged active root
            // is already counted by every competing invalidation.
            return {frame, local.active ? nullptr : current, false, wakes};
        }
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
    // A slot stays assigned across temporary lock drops in the syscall.
    // Complete migration only after saving the live register file. Reap
    // can drop scheduler state, so recheck the caller after each batch.
    for (;;) {
        if (current && (p->life != Life::running || current->phase != Phase::scheduled ||
                        (balance && (current->affinity & placement.idle())) ||
                        !(current->affinity & (1ull << local.id())))) {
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
        if (!rotating || !local.ready.count()) {
            const auto wakes = local.collect_wakes();
            state.reset();
            if (memory)
                activate(*current, local);
            return {frame, local.active ? nullptr : current, false, wakes};
        }
        save(*current, *frame);
        local.enqueue(current - threads);
    }
    auto *next = local.take();
    const auto handoff = dispatch(next, local);
    if (next && p && next->process == p && (memory || local.active)) {
        state.reset();
        if (memory)
            activate(*next, local, true);
        else
            restore_thread(*next, local, true);
        return {handoff.frame, nullptr, false, handoff.wakes};
    }
    if (next && local.active) {
        Guard destination;
        // No blocking VM acquisition under scheduler state. A direct root
        // switch also retires the unassigned caller's final residency bit.
        if (destination.try_acquire(next->process->vm_lock)) {
            select_root(*next->process, local);
            memory.reset();
            state.reset();
            activate(*next, local, true);
            return {handoff.frame, nullptr, false, handoff.wakes};
        }
    }
    deactivate(local);
    return handoff;
}

// Keep only the root residency during this short poll. No running
// thread, admission flag or object claim survives here. A revocation
// can drain the root even with local interrupts masked.
static Return await_post(Cpu &local) {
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
            return {};
        }
    } else {
        local.hits.add();
    }
    if (!local.changes.pending()) {
        auto &thread = local.take_ready();
        auto next = dispatch(&thread, local);
        if (local.active == &thread.process->space.residents()) {
            local.root_reuses.add();
            restore_thread(thread, local, true);
            return {next.frame, nullptr, false, next.wakes};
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
    auto result = transition(frame);
    if (result.polling) {
        if (result.wakes)
            arch::notify_peers(result.wakes, arch::wake_vector);
        result = await_post(Cpu::local());
    }
    result.resume();
}
} // namespace kernel
