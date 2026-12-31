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
        if (wait.armed_on(local.id())) {
            t.phase = wait.reason;
            t.unblock(result(wait.expiration()));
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
            auto *p = thread_owners[slot].get();
            if (!p || p->life != Life::running) {
                local.timers.erase(slot);
                continue;
            }
            const auto wait = thread.phase.read();
            if (!wait.armed_on(local.id())) {
                local.timers.erase(slot);
                continue;
            }
            if (!(thread.affinity & (1ull << local.id())))
                return std::unexpected(Status::unsupported);
            Claim claim;
            if (wait.reason == Phase::event || wait.reason == Phase::word) {
                auto &lock =
                    wait.reason == Phase::event ? p->endpoint.lock : word_bucket(wait.bucket).lock;
                if (!claim.try_acquire(lock))
                    return std::unexpected(Status::busy);
                // A remote wake may have won before the claim. Only
                // this CPU can rearm a deadline with this owner tag.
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
    while (local.timers.expired(time) != max_threads)
        if (!participate(local, batch))
            return false;
    return true;
}

Result<Resume> try_sleep(arch::Frame &frame, Cpu &local) {
    auto &current = *local.current;
    return participate(local, [&]() -> Result<Resume> {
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
