#pragma once
#include "arch/x86_64/platform.hpp"
#include "index/quiescence.hpp"
#include "sync.hpp"

namespace kernel {
// Ordinary scheduling transactions can change ownership, stop processes
// or recycle slots. Disjoint, bounded exchanges participate locally.
class TaskLock {
    alignas(64) TicketLock order_{contention::Group::scheduler};

  public:
    using Domain = index::Quiescence<arch::max_cpus>;
    Domain domain;

    template <class F> void lock(F on_wait) {
        order_.lock(on_wait);
        domain.close([&] {
            on_wait();
            arch::relax();
        });
    }

    [[nodiscard]] bool try_lock() {
        if (!order_.try_lock())
            return false;
        if (domain.try_close())
            return true;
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
