#pragma once
#include <xc/base.hpp>

namespace kernel::index {
using namespace xc;

// A domain outlives its callers. Each CPU has at most one participant.
// Its non-preemptible execution context can
// change CPU-owned data or objects it has exclusively claimed. It must
// leave before waiting for any lock, interrupt or other participant.
// Coordinators serialize separately and may inspect every participant's
// state once close() returns.
template <unsigned N> class Quiescence {
    struct alignas(64) Slot {
        u32 active{};
    };

    alignas(64) u32 closed_{};
    Slot slots_[N]{};

  public:
    class [[nodiscard]] Participant {
        Slot *slot_{};

      public:
        Participant(Quiescence &domain, unsigned cpu) {
            if (__atomic_load_n(&domain.closed_, __ATOMIC_RELAXED))
                return;
            auto &slot = domain.slots_[cpu];
            // Admission and closure have a single global order. At least
            // one side sees the other, including on simultaneous entry.
            __atomic_store_n(&slot.active, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&domain.closed_, __ATOMIC_SEQ_CST)) {
                __atomic_store_n(&slot.active, 0, __ATOMIC_RELEASE);
                return;
            }
            slot_ = &slot;
        }

        Participant(const Participant &) = delete;
        Participant &operator=(const Participant &) = delete;

        ~Participant() {
            if (slot_)
                __atomic_store_n(&slot_->active, 0, __ATOMIC_RELEASE);
        }

        explicit operator bool() const { return slot_ != nullptr; }
    };

    // A participant may have left before the scan reaches its slot.
    // Report the first actual wait separately for each occupied slot.
    template <class F> void close(F wait) {
        __atomic_store_n(&closed_, 1, __ATOMIC_SEQ_CST);
        for (auto &slot : slots_) {
            bool first = true;
            while (__atomic_load_n(&slot.active, __ATOMIC_SEQ_CST)) {
                wait(first);
                first = false;
            }
        }
    }

    [[nodiscard]] bool try_close() {
        __atomic_store_n(&closed_, 1, __ATOMIC_SEQ_CST);
        for (auto &slot : slots_) {
            if (__atomic_load_n(&slot.active, __ATOMIC_SEQ_CST)) {
                open();
                return false;
            }
        }
        return true;
    }

    void open() { __atomic_store_n(&closed_, 0, __ATOMIC_RELEASE); }
};
} // namespace kernel::index
