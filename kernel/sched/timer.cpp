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

// Only the arming CPU edits its tree. A remote wake clears the ownership
// tag. A new wait on the same CPU replaces the slot. A stale leaf can refer
// to a slot reused in another process. Check the directory before touching
// the payload, with the indicated process already protected.
void expire(Cpu &local, TaskGuard &state) {
    const auto time = now();
    auto &timers = local.timers;
    for (;;) {
        const auto slot = timers.expired(time);
        if (slot == max_threads)
            return;
        auto *owner = thread_owners[slot].get();
        if (owner) {
            state.cover(Owners{*owner});
            if (thread_owners[slot].get() == owner && owner->life == Life::running) {
                auto &t = threads[slot];
                const auto wait = t.phase.read();
                if (wait.armed_on(local.id())) {
                    // Detach erases this leaf and clears the bucket tag.
                    auto links = lock_wait(wait);
                    t.unblock(result(wait.expiration()));
                    continue;
                }
            }
        }
        timers.erase(slot);
    }
}

// Batch consecutive leaves of one process. Drop admission before moving
// to a different owner. Completed leaves stay committed on a retry.
bool expire_local(Cpu &local) {
    const auto time = now();
    while (true) {
        const auto first = local.timers.expired(time);
        if (first == max_threads)
            return true;
        auto *owner = thread_owners[first].get();
        if (!owner) {
            local.timers.erase(first);
            continue;
        }
        const auto batch = [&](auto &) -> Result<> {
            for (unsigned n = 0; n < 8; ++n) {
                const auto slot = local.timers.expired(time);
                if (slot == max_threads)
                    return {};
                if (thread_owners[slot].get() != owner) {
                    // A different process cannot rearm this CPU's initial
                    // leaf before we return from the interrupt.
                    if (slot == first)
                        local.timers.erase(slot);
                    return {};
                }
                if (owner->life != Life::running) {
                    local.timers.erase(slot);
                    continue;
                }
                auto &thread = threads[slot];
                const auto wait = thread.phase.read();
                if (!wait.armed_on(local.id())) {
                    local.timers.erase(slot);
                    continue;
                }
                if (!(thread.affinity & (1ull << local.id())))
                    return std::unexpected(Status::unsupported);
                Claim endpoint;
                BucketGuard word;
                if (wait.reason == Phase::event || wait.reason == Phase::word) {
                    if (wait.reason == Phase::event
                            ? !endpoint.try_acquire(owner->endpoint.lock)
                            : !word.try_acquire(word_bucket(wait.bucket).lock))
                        return std::unexpected(Status::busy);
                    // Only this CPU can rearm the leaf. A concurrent wake
                    // invalidates the tag before dropping its claim.
                    if (!thread.phase.read().armed_on(local.id())) {
                        local.timers.erase(slot);
                        continue;
                    }
                    thread.detach();
                } else if (wait.reason == Phase::sleep) {
                    local.timers.erase(slot);
                } else {
                    return std::unexpected(Status::unsupported);
                }
                thread.frame.rax = result(wait.expiration());
                ready_local(thread, local);
            }
            return {};
        };
        if (!participate(local, Owners{*owner}, batch))
            return false;
    }
}

Result<Resume> try_sleep(arch::Frame &frame, Cpu &local) {
    auto &current = *local.current;
    return participate(local, Owners{*current.process}, [&](auto &) -> Result<Resume> {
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
