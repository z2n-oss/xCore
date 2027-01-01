#pragma once
#include "context.hpp"
#include <type_traits>

namespace kernel::sched {
// Never wait for wider ownership while admitted or holding a claim.
// A nested timer lock only edits its own heap and never calls out.
// Service in-flight TLB invalidations while waiting for the owner.
template <class F>
auto participate(Cpu &local, const InitialOwners &owners, F operation)
    -> std::invoke_result_t<F &, Participation &> {
    // Count refusals and claim conflicts against the same bound. A
    // sustained conflict must eventually fall back to exclusive control.
    constexpr unsigned max_attempts = 32;
    for (unsigned attempt = 0; attempt < max_attempts; ++attempt) {
        if (attempt) {
            cooperate(local);
            arch::relax();
        }
        Participation participant(owners);
        if (!participant)
            continue;
        auto outcome = operation(participant);
        if (outcome || outcome.error() != Status::busy)
            return outcome;
    }
    return std::unexpected(Status::busy);
}
} // namespace kernel::sched
