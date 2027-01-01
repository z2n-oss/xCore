#include "timer.hpp"
#include "admission.hpp"
#include "clock.hpp"
#include "dispatch.hpp"
#include "device/device.hpp"
#include "words.hpp"
#include "task/syscall.hpp"
#include "task/identity.hpp"

namespace kernel::sched {
namespace {
void start_slice(Cpu &local) {
    constexpr u64 slice_ns = 5 * monotonic::ms;
    if (local.quantum == forever && (local.current || local.retry_events || local.retry_irqs))
        local.quantum = monotonic::after(now_ns(), slice_ns);
}
} // namespace

void resume_timer(Cpu &local) {
    if (local.quantum == forever && clock_page->scale) {
        start_slice(local);
        arm_earlier(local, local.quantum);
    }
}

Resume timer_interrupt(Cpu &local, arch::Frame &frame) {
    local.ticks.add();
    while (local.retry_irqs) {
        const auto line = __builtin_ctzg(local.retry_irqs);
        local.retry_irqs &= local.retry_irqs - 1;
        retry_interrupt(line);
    }
    if (local.retry_events)
        retry_lifecycle();
    if (!clock_page->scale) {
        if (!local.id())
            __atomic_store_n(&clock_page->uptime_ms, now() + arch::period_ms, __ATOMIC_RELEASE);
        return end_slice(local, frame, SliceEnd::timer, now_ns());
    }

    // Only this CPU inserts timers. Wait cancellation, expiry and
    // migration can remove the previous minimum. Recheck after dispatch.
    local.alarm = forever;
    const auto time = now_ns();
    const bool elapsed = local.quantum <= time;
    auto result = end_slice(local, frame, elapsed ? SliceEnd::timer : SliceEnd::deadline, time);
    if (elapsed || !local.current)
        local.quantum = forever;
    start_slice(local);
    arm_earlier(local, min(local.quantum, local.timers.first_time()));
    return result;
}

namespace {
// Resolve the owner without borrowing a thread. Both entry points then
// protect the owner before following its directory binding and checking
// the complete TID. A concurrent cancellation may retire the original
// thread as soon as DeadlineQueue::expired drops its leaf lock.
ProcessGate *timer_owner(u64 id) {
    auto *cell = thread_cell(TaskId{id}.index());
    return cell ? cell->owner.get() : nullptr;
}

Thread *timer_thread(u64 id, ProcessGate *owner) {
    auto *cell = thread_cell(TaskId{id}.index());
    if (!cell || cell->owner.get() != owner || !owner->object ||
        owner->object->life != Life::running)
        return nullptr;
    auto *thread = cell->object;
    return thread->id == id ? thread : nullptr;
}
} // namespace

void expire(Cpu &local, TaskGuard &state, u64 time) {
    while (const auto id = local.timers.expired(time)) {
        auto *owner = timer_owner(id);
        if (!owner)
            continue;
        state.acquire(Owner{*owner});
        auto *thread = timer_thread(id, owner);
        if (!thread)
            continue;
        const auto wait = thread->phase.read();
        if (wait.armed_on(local.id())) {
            WaitGuard links(*thread);
            thread->unblock(result(wait.expiration()));
        }
    }
}

// Batch consecutive timers of one process. Only this CPU can arm its
// queue, so an early wake can remove the sampled wait or migrate it,
// but cannot install a different local wait during this interrupt.
bool expire_local(Cpu &local, u64 time) {
    while (const auto first = local.timers.expired(time)) {
        auto *owner = timer_owner(first);
        if (!owner)
            continue;
        const auto batch = [&](auto &) -> Result<> {
            for (unsigned n = 0; n < 8; ++n) {
                const auto id = n ? local.timers.expired(time) : first;
                if (!id)
                    break;
                auto *thread = timer_thread(id, owner);
                if (!thread)
                    break;
                const auto wait = thread->phase.read();
                if (!wait.armed_on(local.id()))
                    continue;
                WaitGuard word;
                if (wait.reason == Phase::word) {
                    if (!word.try_acquire(*thread, wait))
                        return std::unexpected(Status::busy);
                    if (!thread->phase.read().armed_on(local.id()))
                        continue;
                } else if (wait.reason != Phase::sleep && wait.reason != Phase::event) {
                    return std::unexpected(Status::unsupported);
                }
                if (!thread->affinity.contains(local.id()))
                    return std::unexpected(Status::unsupported);
                thread->detach();
                thread->frame.rax = result(wait.expiration());
                ready_local(*thread, local);
            }
            return {};
        };
        if (!participate(local, Owner{*owner}, batch))
            return false;
    }
    return true;
}

Result<Resume> try_sleep(arch::Frame &frame, Cpu &local) {
    auto &current = *local.current;
    return participate(local, Owner{*current.process}, [&](auto &) -> Result<Resume> {
        local.admit();
        auto &process = *current.process;
        if (local.changes.pending() || process.life != Life::running)
            return std::unexpected(Status::unsupported);
        save(current, frame);
        current.block(Phase::sleep, frame.rdi);
        current.assigned = false;
        return after_block(local, Assignment::additional, Idle::park);
    });
}

} // namespace kernel::sched
