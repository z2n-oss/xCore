#pragma once
#include "pages.hpp"

namespace kernel::index {
// Segment zero is a directly addressed page owned by the caller.
// Appending to a tier never moves an old root. Each following tier
// consumes one more radix digit of the segment number. The writer
// publishes the segment count only after constructing its contents.
template <class Backend, unsigned Width> class SegmentTail {
    static_assert(Width && (Width & (Width - 1)) == 0);
    static constexpr unsigned bits = __builtin_ctz(page_size / sizeof(u64));
    static constexpr unsigned tiers = (32 - __builtin_ctz(Width) + bits - 1) / bits;
    Pages<Backend, 1, 0> tree_[tiers];

    static unsigned tier(u32 number) { return (31 - __builtin_clz(number)) / bits; }

    static constexpr u64 capacity(unsigned level) { return 1ull << ((level + 1) * bits); }

  public:
    [[nodiscard]] u64 append(u32 number) {
        const auto level = tier(number);
        return tree_[level].frame(number, capacity(level), true);
    }

    u64 lookup(u32 number) const {
        const auto level = tier(number);
        return tree_[level].lookup(number, capacity(level));
    }
};
} // namespace kernel::index
