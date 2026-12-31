#pragma once
#include <xc/syscall.hpp>

namespace xc {
// A single monotonic budget survives retries and clock wrap. Zero permits
// a poll. The infinite wait never needs a clock read.
class Deadline {
    u64 start_{}, budget_{forever};

    constexpr Deadline(u64 start, u64 budget) : start_(start), budget_(budget) {}

  public:
    constexpr Deadline() = default;

    static constexpr Deadline after(u64 now, u64 duration_ms) { return {now, duration_ms}; }

    static Deadline after(u64 duration_ms) {
        return duration_ms == forever ? Deadline{} : after(clock_ms(), duration_ms);
    }

    constexpr bool finite() const { return budget_ != forever; }

    constexpr u64 remaining(u64 now) const {
        if (!finite())
            return forever;
        const auto elapsed = now - start_;
        return elapsed >= budget_ ? 0 : budget_ - elapsed;
    }

    u64 remaining() const { return finite() ? remaining(clock_ms()) : forever; }
};
} // namespace xc
