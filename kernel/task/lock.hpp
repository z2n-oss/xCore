#pragma once
#include "arch/x86_64/platform.hpp"
#include "owners.hpp"
#include "sync.hpp"

namespace kernel {
// Ordinary scheduling transactions can change ownership, stop processes
// or recycle slots. Disjoint, bounded exchanges participate locally.
class TaskLock {
    alignas(64) TicketLock order_{contention::Group::scheduler};

  public:
    using Domain = Admission<arch::max_cpus>;
    Domain domain;

    template <class F> void lock(F on_wait) {
        order_.lock(on_wait);
        const auto start = contention::Probe::timestamp();
        unsigned observed = 0;
        domain.close(Owners::all(), Owners{}, [&](bool first) {
            if constexpr (contention::profiling)
                observed += first;
            on_wait();
            arch::relax();
        });
        contention::closed(contention::Probe::timestamp() - start, observed, false);
    }

    [[nodiscard]] bool try_lock() {
        if (!order_.try_lock())
            return false;
        const auto start = contention::Probe::timestamp();
        if (domain.try_close(Owners::all())) {
            contention::closed(contention::Probe::timestamp() - start, 0, false);
            return true;
        }
        contention::try_close_busy();
        order_.unlock();
        return false;
    }

    void unlock() {
        domain.open();
        order_.unlock();
    }
};

using TaskGuard = HeldLock<TaskLock>;
extern TaskLock scheduler_lock;
void acquire_tasks(TaskGuard &state);
} // namespace kernel
