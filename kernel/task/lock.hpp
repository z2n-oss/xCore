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
    Owner initial_;

    void drain(bool extending) {
        const auto start = contention::Probe::timestamp();
        unsigned observed = 0;
        lock_->domain.drain([&](bool first) {
            if constexpr (contention::profiling)
                observed += first;
            task_wait();
            arch::relax();
        });
        contention::closed(contention::Probe::timestamp() - start, observed, extending);
    }

    void enter(TaskLock &lock, Owner initial) {
        if (lock_)
            panic("task ticket already held");
        lock.order_.lock(task_wait);
        lock_ = &lock;
        initial_ = initial;
    }

  public:
    TaskGuard() = default;

    explicit TaskGuard(TaskLock &lock, Owner owner) { acquire(lock, owner); }

    explicit TaskGuard(TaskLock &lock, AllOwners owners) { acquire(lock, owners); }

    TaskGuard(const TaskGuard &) = delete;
    TaskGuard &operator=(const TaskGuard &) = delete;

    ~TaskGuard() { reset(); }

    explicit operator bool() const { return lock_ != nullptr; }

    bool contains(Owner owner) const { return lock_ && lock_->domain.contains(owner); }

    void cover(auto owner) {
        if (!lock_)
            panic("missing task ticket");
        if (lock_->domain.mark(owner))
            drain(true);
    }

    // The callback can only inspect links already protected by its
    // original scope or a short claim. It must drop the claim before
    // returning. Newly marked owners become usable after the drain.
    template <class F> void gather(F scan) {
        if (!lock_)
            panic("missing task ticket");
        bool changed = false;
        scan([&](Owner owner) {
            const bool added = lock_->domain.mark(owner);
            changed |= added;
            return !added;
        });
        if (changed)
            drain(true);
    }

    void acquire(TaskLock &lock, Owner owner) {
        if (lock_ == &lock)
            return cover(owner);
        enter(lock, owner);
        if (lock.domain.mark(owner))
            drain(false);
        else
            contention::closed(0, 0, false);
    }

    void acquire(TaskLock &lock, AllOwners owners) {
        enter(lock, {});
        lock.domain.mark(owners);
        drain(false);
    }

    void reset() {
        if (lock_) {
            lock_->domain.open();
            lock_->order_.unlock();
            lock_ = nullptr;
        }
    }

    // Only the original caller and the object pinned across this
    // suspension are needed on re-entry. Temporary peer claims expire.
    template <class F> decltype(auto) unlocked(Owner resume, F work) {
        if (!lock_)
            panic("cannot suspend an empty task guard");
        auto &lock = *lock_;
        const auto caller = initial_;
        reset();
        ScopeExit restore{[&] {
            enter(lock, caller);
            lock.domain.mark(caller);
            lock.domain.mark(resume);
            drain(false);
        }};
        return work();
    }
};

} // namespace kernel
