#pragma once
#include "arch/x86_64/instructions.hpp"
#include "log.hpp"
#include <xc/ownership.hpp>

namespace kernel {
using namespace xc;

// Interrupts are masked on entry to the kernel. A lock owner can neither
// sleep nor be preempted. Waiters observe a read-only serving counter.
class TicketLock {
    u32 issued_{};
    u32 serving_{};

  public:
    constexpr TicketLock() = default;
    TicketLock(const TicketLock &) = delete;
    TicketLock &operator=(const TicketLock &) = delete;

    void lock() {
        const auto ticket = __atomic_fetch_add(&issued_, 1, __ATOMIC_RELAXED);
        while (__atomic_load_n(&serving_, __ATOMIC_ACQUIRE) != ticket)
            arch::relax();
    }

    [[nodiscard]] bool try_lock() {
        auto serving = __atomic_load_n(&serving_, __ATOMIC_ACQUIRE);
        return __atomic_compare_exchange_n(&issued_, &serving, serving + 1, false, __ATOMIC_RELAXED,
                                           __ATOMIC_RELAXED);
    }

    void unlock() {
        const auto next = __atomic_load_n(&serving_, __ATOMIC_RELAXED) + 1;
        __atomic_store_n(&serving_, next, __ATOMIC_RELEASE);
    }
};

class [[nodiscard]] Guard {
    TicketLock *owner_{};

  public:
    Guard() = default;

    explicit Guard(TicketLock &lock) { acquire(lock); }

    Guard(const Guard &) = delete ("locks belong to one scope");
    Guard &operator=(const Guard &) = delete ("locks belong to one scope");

    ~Guard() { reset(); }

    explicit operator bool() const { return owner_ != nullptr; }

    void acquire(TicketLock &lock) {
        if (owner_ == &lock)
            return;
        if (owner_)
            panic("lock already held");
        lock.lock();
        owner_ = &lock;
    }

    [[nodiscard]] bool try_acquire(TicketLock &lock) {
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
} // namespace kernel
