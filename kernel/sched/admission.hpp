#pragma once
#include "context.hpp"
#include <type_traits>

namespace kernel::sched {
// Never wait with a claim or admission slot held. Keep servicing any
// in-flight TLB invalidation while the control path closes the domain.
template <class F>
auto participate(Cpu &local, Owners required, F operation, Owners predicted = {})
    -> std::invoke_result_t<F &, TaskLock::Domain::Participant &> {
    auto owners = required | predicted;
    unsigned conflicts = 0;
    for (unsigned attempt = 0; attempt < 512; ++attempt) {
        if (attempt) {
            cooperate(local);
            arch::relax();
        }
        TaskLock::Domain::Participant participant(scheduler_lock.domain, local.id(), owners);
        if (!participant) {
            // A stale prediction must not wait for an unrelated owner.
            // Resolve and extend under mandatory coverage on the retry.
            owners = required;
            contention::admission_busy();
            continue;
        }
        auto outcome = operation(participant);
        if (outcome || outcome.error() != Status::busy || ++conflicts == 32)
            return outcome;
    }
    return std::unexpected(Status::busy);
}
} // namespace kernel::sched
