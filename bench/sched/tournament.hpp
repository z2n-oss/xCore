#pragma once
#include <xc/base.hpp>

namespace bench {
// Fixed-capacity control retained for historical benchmark comparisons.
// Indexed tournament tree. Each thread owns a permanent leaf. An internal
// node holds the slot with the earliest deadline in its subtree. Setting or
// cancelling one timer updates only the path to the root. Ties go to the
// smaller thread slot, matching the original scheduler's tick order.
template <unsigned N> class Deadlines {
    static_assert(N && N <= 255);
    static constexpr xc::u64 forever = ~xc::u64{};
    static constexpr unsigned leaves = [] consteval {
        unsigned count = 2;
        while (count < N)
            count *= 2;
        return count;
    }();

    // Slot N is an inactive sibling for odd capacities and unused subtrees.
    // Internal nodes start at one. Leaves need no explicit winner entries.
    xc::u64 times_[N + 1]{};
    xc::u8 winners_[leaves]{};
    xc::u8 size_{};

    unsigned earlier(unsigned a, unsigned b) const {
        return times_[a] < times_[b] || (times_[a] == times_[b] && a < b) ? a : b;
    }

  public:
    constexpr Deadlines() {
        for (auto &time : times_)
            time = forever;
        for (auto &winner : winners_)
            winner = N;
    }

    unsigned count() const { return size_; }

    bool contains(unsigned slot) const { return times_[slot] != forever; }

    xc::u64 earliest() const { return times_[winners_[1]]; }

    // The scheduler erases a timer when it unblocks the returned thread.
    [[nodiscard]] unsigned expired(xc::u64 now) const {
        return size_ && earliest() <= now ? winners_[1] : N;
    }

    void erase(unsigned slot) { set(slot, forever); }

    void set(unsigned slot, xc::u64 time) {
        const auto old = times_[slot];
        if (old == time)
            return;
        size_ += (time != forever) - (old != forever);
        times_[slot] = time;
        unsigned winner = earlier(slot, slot ^ 1);
        for (unsigned node = (leaves + slot) / 2;; node /= 2) {
            winners_[node] = winner;
            if (node == 1)
                break;
            winner = earlier(winner, winners_[node ^ 1]);
        }
    }
};
} // namespace bench
