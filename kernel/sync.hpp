#pragma once
#include "arch/x86_64/instructions.hpp"
#include "log.hpp"
#include "contention.hpp"
#include <xc/ownership.hpp>

namespace kernel {
using namespace xc;

// Interrupts are masked on entry to the kernel. A lock owner can neither
// sleep nor be preempted. Waiters observe a read-only serving counter.
class TicketLock {
    u32 issued_{};
    u32 serving_{};
    [[no_unique_address]] contention::Probe probe_;

  public:
    constexpr explicit TicketLock(contention::Group group) : probe_(group) {}

    TicketLock(const TicketLock &) = delete;
    TicketLock &operator=(const TicketLock &) = delete;

    template <class F> void lock(F on_wait) {
        const auto ticket = __atomic_fetch_add(&issued_, 1, __ATOMIC_RELAXED);
        u64 queued = 0;
        if (__atomic_load_n(&serving_, __ATOMIC_ACQUIRE) != ticket) {
            queued = probe_.timestamp();
            do {
                on_wait();
                arch::relax();
            } while (__atomic_load_n(&serving_, __ATOMIC_ACQUIRE) != ticket);
        }
        probe_.acquired(queued);
    }

    // A relaxed hint for speculative reads. Only lock/try_lock grant entry.
    bool busy() const {
        return __atomic_load_n(&issued_, __ATOMIC_RELAXED) !=
               __atomic_load_n(&serving_, __ATOMIC_RELAXED);
    }

    [[nodiscard]] bool try_lock() {
        auto serving = __atomic_load_n(&serving_, __ATOMIC_ACQUIRE);
        if (!__atomic_compare_exchange_n(&issued_, &serving, serving + 1, false, __ATOMIC_RELAXED,
                                         __ATOMIC_RELAXED)) {
            probe_.missed();
            return false;
        }
        probe_.acquired(0);
        return true;
    }

    void unlock() {
        probe_.released();
        const auto next = __atomic_load_n(&serving_, __ATOMIC_RELAXED) + 1;
        __atomic_store_n(&serving_, next, __ATOMIC_RELEASE);
    }
};

#ifndef XCORE_LOCK_PROFILE
static_assert(sizeof(TicketLock) == 2 * sizeof(u32));
#endif

// A route is never queued. Check a busy claim without taking its cache
// line away from the owner. Only the successful CAS grants ownership.
class ClaimLock {
    u32 held_{};
    [[no_unique_address]] contention::Probe probe_;

  public:
    constexpr explicit ClaimLock(contention::Group group) : probe_(group) {}

    ClaimLock(const ClaimLock &) = delete;
    ClaimLock &operator=(const ClaimLock &) = delete;

    [[nodiscard]] bool try_lock() {
        u32 free = 0;
        if (__atomic_load_n(&held_, __ATOMIC_RELAXED) ||
            !__atomic_compare_exchange_n(&held_, &free, 1, false, __ATOMIC_ACQUIRE,
                                         __ATOMIC_RELAXED)) {
            probe_.missed();
            return false;
        }
        probe_.acquired(0);
        return true;
    }

    void unlock() {
        probe_.released();
        __atomic_store_n(&held_, 0, __ATOMIC_RELEASE);
    }
};

template <class Lock> class [[nodiscard]] HeldLock {
    Lock *owner_{};

  public:
    HeldLock() = default;

    explicit HeldLock(Lock &lock) { acquire(lock); }

    HeldLock(const HeldLock &) = delete ("locks belong to one scope");
    HeldLock &operator=(const HeldLock &) = delete ("locks belong to one scope");

    ~HeldLock() { reset(); }

    explicit operator bool() const { return owner_ != nullptr; }

    void acquire(Lock &lock) {
        acquire(lock, [] {});
    }

    template <class F> void acquire(Lock &lock, F on_wait) {
        if (owner_ == &lock)
            return;
        if (owner_)
            panic("lock already held");
        lock.lock(on_wait);
        owner_ = &lock;
    }

    [[nodiscard]] bool try_acquire(Lock &lock) {
        if (owner_)
            panic("lock already held");
        if (!lock.try_lock())
            return false;
        owner_ = &lock;
        return true;
    }

    // Reserve or detach state first. The caller retains private ownership
    // of the work while the lock is dropped, including on early return.
    template <class F> decltype(auto) unlocked(F work) {
        if (!owner_)
            panic("cannot suspend an empty guard");
        auto &lock = *owner_;
        reset();
        ScopeExit restore{[&] { acquire(lock); }};
        return work();
    }

    void reset() {
        if (owner_)
            owner_->unlock();
        owner_ = nullptr;
    }
};

using Guard = HeldLock<TicketLock>;
using Claim = HeldLock<ClaimLock>;
} // namespace kernel
