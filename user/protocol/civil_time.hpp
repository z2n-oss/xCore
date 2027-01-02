#pragma once
#include "message.hpp"
#include <xc/result.hpp>

namespace services::civil {
enum class Op : u32 { synchronize = 1, set = 2 };

// The service is the sole writer. A complete UTC offset fits in one
// naturally aligned atomic word. Zero is the unpublished state. Biasing
// the signed difference leaves that value outside the supported range.
class Clock {
    static constexpr u64 bias = u64{1} << 63;
    u64 encoded_{};

  public:
    bool ready() const { return __atomic_load_n(&encoded_, __ATOMIC_ACQUIRE) != 0; }

    [[nodiscard]] Status publish(u64 utc, u64 uptime) {
        if (utc >= bias || uptime >= bias)
            return Status::too_large;
        __atomic_store_n(&encoded_, bias + utc - uptime, __ATOMIC_RELEASE);
        return Status::ok;
    }

    template <class Counter> [[nodiscard]] Result<u64> read(Counter uptime) const {
        const auto value = __atomic_load_n(&encoded_, __ATOMIC_ACQUIRE);
        if (!value)
            return std::unexpected(Status::unavailable);
        const auto now = value - bias + uptime();
        if (now >= bias)
            return std::unexpected(Status::too_large);
        return now;
    }
};

static_assert(sizeof(Clock) == sizeof(u64) && __atomic_always_lock_free(sizeof(u64), nullptr));
} // namespace services::civil
