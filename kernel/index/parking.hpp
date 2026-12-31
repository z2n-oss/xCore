#pragma once
#include <xc/base.hpp>

namespace kernel::index {
// Sender posts before the idle check. Owner parks before its last drain.
// Both pairs are sequentially consistent. A busy observation precedes
// that park, so the drain sees the post, or someone has consumed it.
// The first claim after a park owes a wake unless the owner cancelled it.
class alignas(64) Parking {
    xc::u32 idle_{};

  public:
    bool parked() const { return __atomic_load_n(&idle_, __ATOMIC_SEQ_CST); }

    [[nodiscard]] bool claim() {
        return parked() && __atomic_exchange_n(&idle_, 0, __ATOMIC_SEQ_CST);
    }

    void activate() { (void)claim(); }

    [[nodiscard]] bool park(auto still_empty) {
        __atomic_exchange_n(&idle_, 1, __ATOMIC_SEQ_CST);
        if (still_empty())
            return true;
        activate();
        return false;
    }
};
} // namespace kernel::index
