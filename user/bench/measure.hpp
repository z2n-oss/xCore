#pragma once
#include <xc/base.hpp>

namespace benchmark {
inline xc::u64 timestamp() {
    xc::u32 lo, hi;
    asm volatile("lfence; rdtsc; lfence" : "=a"(lo), "=d"(hi)::"memory");
    return (xc::u64(hi) << 32) | lo;
}

struct Percentiles {
    xc::u64 p50, p95, p99;
};

// In-place heapsort keeps the report's stack usage constant. Call only after
// the last producer has finished writing the series.
[[nodiscard]] inline Percentiles percentiles(xc::u64 *data, xc::usize count) {
    if (!count)
        return {};
    auto sift = [&](xc::usize i, xc::usize end) {
        const auto value = data[i];
        while (i * 2 + 1 < end) {
            auto child = i * 2 + 1;
            if (child + 1 < end && data[child] < data[child + 1])
                ++child;
            if (data[child] <= value)
                break;
            data[i] = data[child];
            i = child;
        }
        data[i] = value;
    };
    for (xc::usize i = count / 2; i; --i)
        sift(i - 1, count);
    for (xc::usize end = count - 1; end; --end) {
        const auto top = data[0];
        data[0] = data[end];
        data[end] = top;
        sift(0, end);
    }
    const auto rank = [&](xc::usize p) {
        const auto position = count / 100 * p + (count % 100 * p + 99) / 100;
        return data[position - 1];
    };
    return {rank(50), rank(95), rank(99)};
}
} // namespace benchmark
