#include "timer.hpp"
#include "admission.hpp"
#include "clock.hpp"
#include "dispatch.hpp"
#include "words.hpp"
#include "task/syscall.hpp"
#include "task/identity.hpp"

namespace kernel::sched {
void tick(Cpu &local) {
    local.ticks.add();
    if (local.current)
        local.preemptions.add();
    if (!local.id())
        __atomic_store_n(&clock_page->uptime_ms, now() + arch::tick_ms, __ATOMIC_RELEASE);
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

void expire(Cpu &local, TaskGuard &state) {
    const auto time = now();
    while (const auto id = local.timers.expired(time)) {
        auto *owner = timer_owner(id);
        if (!owner)
            continue;
        state.cover(Owner{*owner});
        auto *thread = timer_thread(id, owner);
        if (!thread)
            continue;
        const auto wait = thread->phase.read();
        if (wait.armed_on(local.id())) {
            auto links = lock_wait(wait);
            thread->unblock(result(wait.expiration()));
        }
    }
}

// Batch consecutive timers of one process. Only this CPU can arm its
// queue, so an early wake can remove the sampled wait or migrate it,
// but cannot install a different local wait during this interrupt.
bool expire_local(Cpu &local) {
    const auto time = now();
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
                Claim endpoint;
                BucketGuard word;
                if (wait.reason == Phase::event || wait.reason == Phase::word) {
                    if (wait.reason == Phase::event
                            ? !endpoint.try_acquire(thread->process->endpoint.lock)
                            : !word.try_acquire(word_bucket(wait.bucket).lock))
                        return std::unexpected(Status::busy);
                    // A racing wake can run and migrate the thread. Check
                    // its wait under the claim before reading affinity.
                    if (!thread->phase.read().armed_on(local.id()))
                        continue;
                } else if (wait.reason != Phase::sleep) {
                    return std::unexpected(Status::unsupported);
                }
                if (!(thread->affinity & (1ull << local.id())))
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
