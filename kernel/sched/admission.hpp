#pragma once
#include "context.hpp"
#include <type_traits>

namespace kernel::sched {
// Never wait with a claim or admission slot held. Keep servicing any
// in-flight TLB invalidation while the control path closes the domain.
template <class F>
auto participate(Cpu &local, InitialOwners owners, F operation)
    -> std::invoke_result_t<F &, TaskLock::Domain::Participant &> {
    // Count refusals and claim conflicts against the same bound. A
    // sustained conflict must eventually queue behind the writer.
    constexpr unsigned max_attempts = 32;
    for (unsigned attempt = 0; attempt < max_attempts; ++attempt) {
        if (attempt) {
            cooperate(local);
            arch::relax();
        }
        TaskLock::Domain::Participant participant(scheduler_lock.domain, local.id(), owners);
        if (!participant) {
            contention::admission_busy();
            continue;
        }
        auto outcome = operation(participant);
        if (outcome || outcome.error() != Status::busy)
            return outcome;
    }
    return std::unexpected(Status::busy);
}
} // namespace kernel::sched
