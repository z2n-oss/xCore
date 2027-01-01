#pragma once
#include <xc/clock.hpp>

namespace kernel::arch::alarm {
using namespace xc;

// Invert the Q32 clock conversion once, rounding up. DIVQ needs the
// upper half below the divisor. Clamp targets beyond the counter range.
inline u64 counter_target(u64 origin, u64 ns, u64 scale) {
    if (ns >> 32 >= scale)
        return forever;
    u64 ticks, remainder;
    asm("divq %4" : "=a"(ticks), "=d"(remainder) : "a"(ns << 32), "d"(ns >> 32), "rm"(scale));
    return ticks >= forever - origin ? forever : origin + ticks + (remainder != 0);
}

// A zero LAPIC count disables the timer. The handler rechecks long
// deadlines at each hardware limit.
constexpr u32 countdown(u64 ns, u32 ticks, u64 interval) {
    const u64 limit = ~0u * interval;
    if (ns >= limit / ticks)
        return ~0u;
    return u32((max(ns, 1) * ticks + interval - 1) / interval);
}
} // namespace kernel::arch::alarm
