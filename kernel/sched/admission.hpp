#pragma once
#include "context.hpp"

namespace kernel::sched {
// Never wait with a claim or admission slot held. Keep servicing any
// in-flight TLB invalidation while the control path closes the domain.
template <class F> auto participate(Cpu &local, F operation) -> decltype(operation()) {
    unsigned conflicts = 0;
    for (unsigned attempt = 0; attempt < 512; ++attempt) {
        if (attempt) {
            cooperate(local);
            arch::relax();
        }
        TaskLock::Domain::Participant participant(scheduler_lock.domain, local.id(), Owners::all());
        if (!participant) {
            contention::admission_busy();
            continue;
        }
        auto outcome = operation();
        if (outcome || outcome.error() != Status::busy || ++conflicts == 32)
            return outcome;
    }
    return std::unexpected(Status::busy);
}
} // namespace kernel::sched
