#pragma once
#include <xc/abi.hpp>

namespace xc::monotonic {
inline constexpr u64 ms = 1'000'000;

constexpr u64 milliseconds(u64 duration) {
    return duration > forever / ms ? forever : duration * ms;
}

constexpr u64 ceil_ms(u64 duration) {
    return duration == forever ? forever : duration / ms + (duration % ms != 0);
}

// A coarse reading denotes the start of an interval. Add its width
// once when converting a positive duration, never on subsequent waits.
constexpr u64 after(u64 start, u64 duration, u32 uncertainty = 0) {
    if (!duration)
        return start;
    if (duration >= forever - start || uncertainty >= forever - start - duration)
        return forever;
    return start + duration + uncertainty;
}

inline u64 counter() {
    u32 low, high;
    asm volatile("lfence; rdtsc" : "=a"(low), "=d"(high)::"memory");
    return low | (u64{high} << 32);
}

// The boot scale is nanoseconds per TSC tick in unsigned Q32. The
// product need only be shifted, even on the freestanding path.
constexpr u64 convert(u64 ticks, u64 scale) {
    using Wide = unsigned __int128;
    return static_cast<u64>((Wide{ticks} * scale) >> 32);
}

constexpr u64 from_counter(const abi::Clock &clock, u64 ticks) {
    return convert(ticks - clock.origin, clock.scale);
}

inline u64 read(const abi::Clock &clock) {
    if (clock.scale)
        return from_counter(clock, counter());
    return __atomic_load_n(&clock.uptime_ms, __ATOMIC_ACQUIRE) * ms;
}
} // namespace xc::monotonic
