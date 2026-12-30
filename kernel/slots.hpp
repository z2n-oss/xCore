#pragma once
#include <xc/base.hpp>

namespace kernel {
using namespace xc;

// Two levels suffice for all fixed-capacity kernel tables. No object is
// visible until its owner publishes the returned index.
template <unsigned N> class Slots {
    static constexpr unsigned words = (N + 63) / 64;
    static_assert(N && words <= 64);

    static constexpr u64 prefix(unsigned bits) { return ~u64{} >> (64 - bits); }

    u64 nonempty_ = prefix(words);
    u64 free_[words]{};

  public:
    constexpr Slots() {
        for (auto &word : free_)
            word = ~u64{};
        if constexpr (N % 64)
            free_[words - 1] = prefix(N % 64);
    }

    unsigned take() {
        if (!nonempty_)
            return N;
        const unsigned i = __builtin_ctzll(nonempty_);
        auto &word = free_[i];
        const unsigned index = i * 64 + __builtin_ctzll(word);
        word &= word - 1;
        if (!word)
            nonempty_ &= ~(1ull << i);
        return index;
    }

    void give(unsigned index) {
        free_[index / 64] |= 1ull << (index % 64);
        nonempty_ |= 1ull << (index / 64);
    }
};
} // namespace kernel
