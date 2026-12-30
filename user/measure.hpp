#pragma once
#include <xc/base.hpp>

namespace benchmark {
inline xc::u64 timestamp() {
    xc::u32 lo, hi;
    asm volatile("lfence; rdtsc; lfence" : "=a"(lo), "=d"(hi)::"memory");
    return (xc::u64(hi) << 32) | lo;
}
} // namespace benchmark
