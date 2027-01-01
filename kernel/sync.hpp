#pragma once
#include "arch/x86_64/instructions.hpp"
#include "log.hpp"
#include "diag/contention.hpp"
#include <xc/ownership.hpp>

namespace kernel {
using namespace xc;

// Interrupts are masked on entry to the kernel. A lock owner can neither
// sleep nor be preempted. Waiters observe a read-only serving counter.
namespace detail {
// A blocking-only queue never issues a ticket based on a stale snapshot.
// Its owner can release with a store while another CPU takes a number.
struct Tickets {
    u32 issued, serving;

    constexpr explicit Tickets(u32 first) : issued(first), serving(first) {}

    struct Turn {
        u32 number, owner;
    };

    Turn take() { return {__atomic_fetch_add(&issued, 1, __ATOMIC_RELAXED), owner()}; }

    u32 owner() const { return __atomic_load_n(&serving, __ATOMIC_ACQUIRE); }

    bool busy() const {
        return __atomic_load_n(&issued, __ATOMIC_RELAXED) !=
               __atomic_load_n(&serving, __ATOMIC_RELAXED);
    }

    void advance() {
        const auto next = __atomic_load_n(&serving, __ATOMIC_RELAXED) + 1;
        __atomic_store_n(&serving, next, __ATOMIC_RELEASE);
    }
};

// Conditional acquisition must compare both halves in one operation.
// A CPU paused for a full counter cycle could otherwise claim a busy lock.
struct TryTickets {
    static constexpr u64 issue = u64{1} << 32;
    u64 state;

    constexpr explicit TryTickets(u32 first) : state(issue * first + first) {}

    Tickets::Turn take() {
        const auto before = __atomic_fetch_add(&state, issue, __ATOMIC_SEQ_CST);
        return {u32(before >> 32), u32(before)};
    }

    u32 owner() const { return u32(__atomic_load_n(&state, __ATOMIC_ACQUIRE)); }

    bool busy() const {
        const auto snapshot = __atomic_load_n(&state, __ATOMIC_SEQ_CST);
        return (snapshot >> 32) != u32(snapshot);
    }

    bool claim() {
        auto before = __atomic_load_n(&state, __ATOMIC_RELAXED);
        return (before >> 32) == u32(before) &&
               __atomic_compare_exchange_n(&state, &before, before + issue, false, __ATOMIC_SEQ_CST,
                                           __ATOMIC_RELAXED);
    }

    void advance() {
        // Only the owner edits the low half. Cancel carry on wrap so
        // concurrent arrivals in the high half retain their place.
        const auto serving = u32(__atomic_load_n(&state, __ATOMIC_RELAXED));
        __atomic_fetch_add(&state, serving == ~u32{} ? 1 - issue : 1, __ATOMIC_RELEASE);
    }
};

template <class Counters> class TicketQueue {
    Counters counters_;
    [[no_unique_address]] contention::Probe probe_;

  public:
    constexpr explicit TicketQueue(contention::Group group, u32 first = 0)
        : counters_(first), probe_(group) {}

    TicketQueue(const TicketQueue &) = delete;
    TicketQueue &operator=(const TicketQueue &) = delete;

    template <class F> void lock(F on_wait) {
        const auto [ticket, owner] = counters_.take();
        u64 queued = 0;
        if (owner != ticket) {
            queued = probe_.timestamp();
            do {
                on_wait();
                arch::relax();
            } while (counters_.owner() != ticket);
        }
        probe_.acquired(queued);
    }

    bool busy() const { return counters_.busy(); }

    [[nodiscard]] bool try_lock()
        requires requires { counters_.claim(); }
    {
        if (!counters_.claim()) {
            probe_.missed();
            return false;
        }
        probe_.acquired(0);
        return true;
    }

    void unlock() {
        probe_.released();
        counters_.advance();
    }
};
} // namespace detail

using TicketLock = detail::TicketQueue<detail::TryTickets>;
using BlockingLock = detail::TicketQueue<detail::Tickets>;

#ifndef XCORE_LOCK_PROFILE
static_assert(sizeof(TicketLock) == 2 * sizeof(u32));
#endif

// A route is never queued. Check a busy claim without taking its cache
// line away from the owner. Only the successful CAS grants ownership.
class ClaimLock {
    u32 held_{};

  protected:
    [[no_unique_address]] contention::Probe probe_;

    bool claim() {
        u32 free = 0;
        return !__atomic_load_n(&held_, __ATOMIC_RELAXED) &&
               __atomic_compare_exchange_n(&held_, &free, 1, false, __ATOMIC_SEQ_CST,
                                           __ATOMIC_RELAXED);
    }

  public:
    constexpr explicit ClaimLock(contention::Group group) : probe_(group) {}

    ClaimLock(const ClaimLock &) = delete;
    ClaimLock &operator=(const ClaimLock &) = delete;

    [[nodiscard]] bool try_lock() {
        if (!claim()) {
            probe_.missed();
            return false;
        }
        probe_.acquired(0);
        return true;
    }

    bool busy() const { return __atomic_load_n(&held_, __ATOMIC_SEQ_CST); }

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

using BlockingGuard = HeldLock<BlockingLock>;
using Guard = HeldLock<TicketLock>;
} // namespace kernel
