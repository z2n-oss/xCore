#pragma once
#include <xc/base.hpp>

namespace kernel::vm {
using namespace xc;

// One writer, serialized by the address-space lock. Page alignment leaves
// room for the destination mask and a short run length in the same atomic
// word. A zero run length requests a complete local root reload.
class Shootdown {
    static_assert(page_size == 4096 && __atomic_always_lock_free(sizeof(u64), nullptr));
    u64 request_{};

  public:
    static constexpr unsigned max_cpus = 8, max_pages = 15;

    void publish(u32 targets, u64 first, usize pages) {
        const u64 count = pages <= max_pages ? pages : 0;
        __atomic_store_n(&request_, first | (count << max_cpus) | targets, __ATOMIC_RELEASE);
    }

    template <class F> bool service(unsigned cpu, F invalidate) {
        const auto request = __atomic_load_n(&request_, __ATOMIC_ACQUIRE);
        const auto flag = 1ull << cpu;
        if (!(request & flag))
            return false;
        invalidate(align_down(request), unsigned(request >> max_cpus) & max_pages);
        // The CPU cannot leave the root in the middle of this handler.
        // After acknowledging, never access the old page or request data.
        __atomic_fetch_and(&request_, ~flag, __ATOMIC_RELEASE);
        return true;
    }

    u32 pending() const {
        return __atomic_load_n(&request_, __ATOMIC_ACQUIRE) & ((1u << max_cpus) - 1);
    }

    // A CPU which switched away before seeing the IPI has already dropped
    // its translations. Re-entry is excluded until the writer clears the
    // request. A late IPI can only service the active root's current batch.
    bool outstanding(u32 residents) const { return pending() & residents; }

    void clear() { __atomic_store_n(&request_, 0, __ATOMIC_RELEASE); }
};
} // namespace kernel::vm
