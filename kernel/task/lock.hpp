#pragma once
#include "arch/x86_64/platform.hpp"
#include "owners.hpp"
#include "sync.hpp"

namespace kernel {
class TaskLock {
    friend class TaskGuard;
    alignas(64) BlockingLock order_{contention::Group::scheduler};

  public:
    using Domain = Admission<arch::max_cpus>;
    Domain domain;
};

extern TaskLock scheduler_lock;
void task_wait();

class [[nodiscard]] TaskGuard {
    TaskLock *lock_{};
    Owners held_;

    void close(Owners next, bool extending) {
        const auto start = contention::Probe::timestamp();
        unsigned observed = 0;
        lock_->domain.close(next, held_, [&](bool first) {
            if constexpr (contention::profiling)
                observed += first;
            task_wait();
            arch::relax();
        });
        contention::closed(contention::Probe::timestamp() - start, observed, extending);
        held_ = next;
    }

  public:
    TaskGuard() = default;

    explicit TaskGuard(TaskLock &lock, Owners owners) { acquire(lock, owners); }

    TaskGuard(const TaskGuard &) = delete;
    TaskGuard &operator=(const TaskGuard &) = delete;

    ~TaskGuard() { reset(); }

    explicit operator bool() const { return lock_ != nullptr; }

    bool contains(Owners more) const { return held_.contains(more); }

    void cover(Owners more) {
        if (!lock_)
            panic("missing task ticket");
        if (!contains(more))
            close(held_ | more, true);
    }

    void acquire(TaskLock &lock, Owners owners) {
        if (lock_ == &lock)
            return cover(owners);
        if (lock_)
            panic("different task ticket already held");
        lock.order_.lock(task_wait);
        lock_ = &lock;
        // A registry-only ticket still has an initial, empty closure.
        close(owners, false);
    }

    void reset() {
        if (lock_) {
            if (held_.bits())
                lock_->domain.open();
            lock_->order_.unlock();
            lock_ = nullptr;
            held_ = {};
        }
    }

    template <class F> decltype(auto) unlocked(F work) {
        if (!lock_)
            panic("cannot suspend an empty task guard");
        auto &lock = *lock_;
        const auto owners = held_;
        reset();
        ScopeExit restore{[&] { acquire(lock, owners); }};
        return work();
    }
};

} // namespace kernel
