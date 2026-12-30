#pragma once
#include <xc/base.hpp>

namespace kernel::index {
// A sender publishes runnable slots before clearing the destination bit.
// A CPU sets its own bit before the final drain. Atomic read-modify-write
// ordering ensures the CPU sees the post or the sender sees the bit.
class alignas(64) Parking {
    xc::u32 idle_{};

  public:
    xc::u32 idle() const { return __atomic_load_n(&idle_, __ATOMIC_RELAXED); }

    void park(xc::u32 mask) { __atomic_fetch_or(&idle_, mask, __ATOMIC_ACQ_REL); }

    [[nodiscard]] xc::u32 claim(xc::u32 mask) {
        return __atomic_fetch_and(&idle_, ~mask, __ATOMIC_ACQ_REL) & mask;
    }

    // Only this CPU parks itself. A post can race with a parking CPU
    // even when the sender holds exclusive scheduling state.
    void set_idle(xc::u32 mask, bool parked) {
        if (parked)
            park(mask);
        else if (idle() & mask)
            (void)claim(mask);
    }
};
} // namespace kernel::index
