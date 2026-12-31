#pragma once
#include <xc/base.hpp>

namespace kernel::index {
// Sender posts before the idle check. Owner parks before its last drain.
// Both pairs are sequentially consistent. A busy observation precedes
// that park, so the drain sees the post, or someone has consumed it.
// The first claim after a park owes a wake unless the owner cancelled it.
template <unsigned N> class Parking {
    static_assert(N && N <= 32);

    struct alignas(64) Cell {
        xc::u32 idle{};
    } cells_[N];

  public:
    bool parked(unsigned cpu) const { return __atomic_load_n(&cells_[cpu].idle, __ATOMIC_SEQ_CST); }

    // Advisory only. Inspect eligible CPUs in placement order and stop
    // at the first parked owner. Only claim() can create an IPI debt.
    xc::u32 idle_target(xc::u32 eligible) const {
        eligible &= xc::u32((1ull << N) - 1);
        for (; eligible; eligible &= eligible - 1)
            if (parked(__builtin_ctz(eligible)))
                return eligible & -eligible;
        return 0;
    }

    [[nodiscard]] xc::u32 claim(unsigned target) {
        if (!parked(target))
            return 0;
        return __atomic_exchange_n(&cells_[target].idle, 0, __ATOMIC_SEQ_CST) ? 1u << target : 0;
    }

    // Called by the owner before handling work. No other CPU can set it.
    void activate(unsigned cpu) { (void)claim(cpu); }

    [[nodiscard]] bool park(unsigned cpu, auto still_empty) {
        __atomic_exchange_n(&cells_[cpu].idle, 1, __ATOMIC_SEQ_CST);
        if (still_empty())
            return true;
        (void)claim(cpu);
        return false;
    }
};
} // namespace kernel::index
