#pragma once
#include <xc/base.hpp>

namespace benchmark {
// These probes require a single translation shared by all writers.
// Keep each tag and its complement together. Divide lines only when
// necessary, in powers of two so each slice divides the page exactly.
constexpr xc::u32 page_stride(xc::u32 writers) {
    constexpr auto words = xc::page_size / sizeof(xc::u64);
    for (xc::u32 width = 64 / sizeof(xc::u64); width >= 2; width /= 2)
        if (writers && writers <= words / width)
            return width;
    return 0;
}
} // namespace benchmark
