#pragma once
#include <xc/thread.hpp>

namespace xc {
// Place in a writable shared region. Each thread can own one such mutex.
// A dead owner cannot strand a waiter. The protected state must tolerate
// interruption, for example by publishing a complete value in one store.
class SharedMutex {
    u64 state_{};

    u32 &wait_key() { return *reinterpret_cast<u32 *>(&state_); }

    static void disarm() {
        __atomic_store_n(&current_rings().submissions->release_address, 0, __ATOMIC_RELEASE);
    }

    static void unlock(SharedMutex *mutex) {
        const auto previous = __atomic_exchange_n(&mutex->state_, 0, __ATOMIC_RELEASE);
        if (previous & abi::owner_waiters)
            wake_word(mutex->wait_key());
        disarm();
    }

    bool replace(u64 &expected, u64 desired) {
        return __atomic_compare_exchange_n(&state_, &expected, desired, false, __ATOMIC_ACQUIRE,
                                           __ATOMIC_RELAXED);
    }

  public:
    using Guard = UniqueResource<SharedMutex *, unlock>;

    SharedMutex() = default;
    SharedMutex(const SharedMutex &) = delete;
    SharedMutex &operator=(const SharedMutex &) = delete;

    [[nodiscard]] Result<Guard> lock() {
        auto &slot = current_rings().submissions->release_address;
        if (__atomic_load_n(&slot, __ATOMIC_RELAXED))
            return std::unexpected(Status::busy);
        __atomic_store_n(&slot, detail::address(&state_), __ATOMIC_RELEASE);
        const auto mine = abi::exit_owner(thread_id());
        u64 observed{};
        if (replace(observed, mine))
            return Guard{this};

        // A woken waiter inherits responsibility for waking its successor.
        // Keep that obligation even when another thread acquired first.
        for (;;) {
            if (!observed) {
                if (replace(observed, mine | abi::owner_waiters))
                    return Guard{this};
                continue;
            }
            const auto marked = observed | abi::owner_waiters;
            if (observed != marked && !replace(observed, marked))
                continue;
            const auto status = wait_word(wait_key(), u32(marked));
            if (status != Status::ok && status != Status::conflict) {
                wake_word(wait_key());
                disarm();
                return std::unexpected(status);
            }
            observed = 0;
        }
    }
};
} // namespace xc
