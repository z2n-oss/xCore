#pragma once
#include <xc/base.hpp>
#include <type_traits>

namespace kernel {
using namespace xc;

// One bit per available slot. Each upper level indexes only nonempty words
// below it. Single-word tables need no summary, and a 4 GiB frame map needs
// just four levels. Synchronization belongs to the table's owner.
template <unsigned N, bool InitiallyFull = true> class Slots {
    template <unsigned, bool> friend class Slots;
    static_assert(N > 0);
    static constexpr unsigned count = (N - 1) / 64 + 1;
    static constexpr u64 tail = ~u64{} >> ((64 - N % 64) % 64);

    struct Empty {};

    [[no_unique_address]] std::conditional_t<count == 1, Empty, Slots<count, InitiallyFull>>
        nonempty_{};
    u64 available_[count]{};

    static constexpr u64 mask(unsigned i) { return 1ull << (i % 64); }

    constexpr unsigned lowest_word() const {
        if constexpr (count == 1)
            return available_[0] ? 0 : 1;
        else
            return nonempty_.first();
    }

    constexpr void remove(unsigned index) {
        const auto i = index / 64;
        auto &word = available_[i];
        word &= ~mask(index);
        if constexpr (count > 1)
            if (!word)
                nonempty_.remove(i);
    }

    template <class F> static constexpr void visit(unsigned i, u64 bits, F &fn) {
        while (bits) {
            fn(i * 64 + unsigned(__builtin_ctzll(bits)));
            bits &= bits - 1;
        }
    }

  public:
    constexpr Slots() {
        if constexpr (InitiallyFull) {
            for (auto &word : available_)
                word = ~u64{};
            available_[count - 1] = tail;
        }
    }

    [[nodiscard]] constexpr bool contains(unsigned index) const {
        return index < N && (available_[index / 64] & mask(index));
    }

    [[nodiscard]] constexpr bool full() const
        requires(count == 1)
    {
        return available_[0] == tail;
    }

    [[nodiscard]] constexpr unsigned first() const {
        const auto i = lowest_word();
        return i == count ? N : i * 64 + unsigned(__builtin_ctzll(available_[i]));
    }

    [[nodiscard]] constexpr unsigned take() {
        const auto i = lowest_word();
        if (i == count)
            return N;
        auto &word = available_[i];
        const auto index = i * 64 + unsigned(__builtin_ctzll(word));
        word &= word - 1;
        if constexpr (count > 1)
            if (!word)
                nonempty_.remove(i);
        return index;
    }

    // Return false for out-of-range requests and duplicate operations.
    constexpr bool give(unsigned index) {
        if (index >= N)
            return false;
        const auto i = index / 64;
        auto &word = available_[i];
        if constexpr (count > 1)
            if (!word)
                nonempty_.give(i);
        const auto bit = mask(index);
        const bool fresh = !(word & bit);
        word |= bit;
        return fresh;
    }

    constexpr bool erase(unsigned index) {
        if (!contains(index))
            return false;
        remove(index);
        return true;
    }

    // Each callback may remove the current bit. The complement walk is
    // intended for small capability tables with one or two machine words.
    template <class F> constexpr void each(F fn) const {
        if constexpr (count == 1)
            visit(0, available_[0], fn);
        else
            nonempty_.each([&](unsigned i) { visit(i, available_[i], fn); });
    }

    template <class F> constexpr void allocated(F fn) const {
        for (unsigned i = 0; i < count; ++i)
            visit(i, ~available_[i] & (i + 1 == count ? tail : ~u64{}), fn);
    }
};
} // namespace kernel
