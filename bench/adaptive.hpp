#pragma once
#include "../kernel/index/ranges.hpp"

namespace bench {
using namespace kernel::index;

// Keep a bounded ordered chain while the whole mapping set is tiny.
// Promotion consumes the already sorted records in a single pass. Stay
// indexed until empty, so oscillation near the threshold cannot thrash.
template <class T, class Large, unsigned Limit> class Adaptive : public Large {
    static constexpr unsigned indexed = ~0u;
    unsigned size_{};

  public:
    T *lower(u64 va) const {
        if (size_ == indexed)
            return Large::lower(va);
        if (!this->last_ || this->last_->end <= va)
            return nullptr;
        auto *node = this->first_;
        while (node->end <= va)
            node = node->next;
        return node;
    }

    T *lookup(u64 va) const {
        if (size_ == indexed)
            return Large::lookup(va);
        const auto *last = this->last_;
        if (!last || last->end <= va)
            return nullptr;
        auto *node = this->first_;
        while (node->end <= va)
            node = node->next;
        return node->begin <= va ? node : nullptr;
    }

    u64 find(Fit fit) const {
        if (size_ == indexed)
            return Large::find(fit);
        auto start = minimum_address;
        for (auto *node = this->first_; node; node = node->next) {
            if (auto found = fit.between(start, node->begin))
                return found;
            start = node->end;
        }
        return fit.between(start, end_address);
    }

    bool insert(T *item) {
        if (size_ < Limit) {
            auto *next = lower(item->begin);
            if (next && next->begin < item->end)
                return false;
            this->link(item, next);
            ++size_;
            return true;
        }
        if (size_ == Limit) {
            if (!this->template promote<Limit>())
                return false;
            size_ = indexed;
        }
        return Large::insert(item);
    }

    void erase(T *item) {
        if (size_ == indexed) {
            Large::erase(item);
            if (!this->first_)
                size_ = 0;
        } else {
            this->unlink(item);
            --size_;
        }
    }

    void resize(T *item, u64 end) {
        if (size_ == indexed)
            Large::resize(item, end);
        else
            item->end = end;
    }

    bool valid() const {
        if (size_ == indexed)
            return Large::valid();
        unsigned n = 0;
        T *previous = nullptr;
        for (auto *node = this->first_; node; node = node->next) {
            if (previous != node->previous || node->begin < Ordered<T>::before(node))
                return false;
            previous = node;
            ++n;
        }
        return n == size_ && previous == this->last_;
    }
};

template <template <class> class Index, unsigned Limit> struct Small {
    template <class T> using Table = Adaptive<T, Index<T>, Limit>;
};
} // namespace bench
