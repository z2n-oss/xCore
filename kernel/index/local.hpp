#pragma once
#include <xc/base.hpp>

namespace kernel::index {
using namespace xc;

// Multiple senders can notify one owner. The caller holds a reference to
// a posted slot until its owner consumes it. A repeated signal coalesces.
// A concurrent post belongs either to this exchange or to the next drain.
template <unsigned N> class alignas(64) Signals {
    static_assert(N && __atomic_always_lock_free(sizeof(u64), nullptr));
    u64 bits_[(N + 63) / 64]{};

  public:
    bool post(unsigned slot) {
        const u64 mask = 1ull << (slot % 64);
        return !(__atomic_fetch_or(&bits_[slot / 64], mask, __ATOMIC_RELEASE) & mask);
    }

    bool pending() const {
        for (const auto &word : bits_)
            if (__atomic_load_n(&word, __ATOMIC_ACQUIRE))
                return true;
        return false;
    }

    template <class F> void drain(F take) {
        unsigned base = 0;
        for (auto &word : bits_) {
            if (__atomic_load_n(&word, __ATOMIC_RELAXED)) {
                auto bits = __atomic_exchange_n(&word, 0, __ATOMIC_ACQUIRE);
                for (; bits; bits &= bits - 1)
                    take(base + unsigned(__builtin_ctzll(bits)));
            }
            base += 64;
        }
    }
};

// Only the owning CPU edits this FIFO. Slot zero is a sentinel, so a
// single array stores the two ends and constant-time cancellation links.
template <unsigned N> class LocalQueue {
    static_assert(N && N <= 255);

    struct Links {
        u8 next, previous;
    };

    Links links_[N + 1]{};
    u8 size_{};

  public:
    unsigned count() const { return size_; }

    unsigned first() const { return size_ ? links_[0].next - 1 : N; }

    bool contains(unsigned slot) const {
        return links_[slot + 1].previous || links_[0].next == slot + 1;
    }

    bool push(unsigned slot) {
        if (contains(slot))
            return false;
        auto &tail = links_[0].previous;
        links_[slot + 1].previous = tail;
        links_[tail].next = slot + 1;
        tail = slot + 1;
        ++size_;
        return true;
    }

    bool erase(unsigned slot) {
        if (!contains(slot))
            return false;
        auto [next, previous] = links_[slot + 1];
        links_[previous].next = next;
        links_[next].previous = previous;
        links_[slot + 1] = {};
        --size_;
        return true;
    }

    unsigned take() {
        const auto slot = first();
        if (slot < N)
            erase(slot);
        return slot;
    }
};
} // namespace kernel::index
