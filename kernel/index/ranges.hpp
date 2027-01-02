#pragma once
#include <xc/base.hpp>

namespace kernel::index {
using namespace xc;

constexpr u64 minimum_address = page_size;
constexpr u64 end_address = 1ull << 47;

struct Fit {
    u64 bytes, alignment, phase, minimum;

    u64 between(u64 lo, u64 hi) const {
        const auto start = max(lo, minimum);
        const auto aligned = start + ((phase - start) & (alignment - 1));
        return aligned + bytes <= hi ? aligned : 0;
    }
};

// The index borrows the records. A detached run retains its forward
// links so its owner can defer destruction until retirement completes.
template <class T> class Ordered {
    T *first_{};
    T *last_{};

  public:
    Ordered() = default;
    Ordered(const Ordered &) = delete;
    Ordered &operator=(const Ordered &) = delete;

    void reset() { first_ = last_ = nullptr; }

    void link(T *item, T *next) {
        auto *previous = next ? next->previous : last_;
        item->previous = previous;
        item->next = next;
        (previous ? previous->next : first_) = item;
        (next ? next->previous : last_) = item;
    }

    void unlink(T *first, T *last) {
        (last->next ? last->next->previous : last_) = first->previous;
        (first->previous ? first->previous->next : first_) = last->next;
    }

    void unlink(T *item) { unlink(item, item); }

    static u64 before(const T *item) {
        return item->previous ? item->previous->end : minimum_address;
    }

    u64 tail(Fit fit) const {
        return fit.between(last_ ? last_->end : minimum_address, end_address);
    }

    T *first() const { return first_; }

    T *last() const { return last_; }
};
} // namespace kernel::index
