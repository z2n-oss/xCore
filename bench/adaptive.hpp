#pragma once
#include "../kernel/index/ranges.hpp"

namespace bench {
using namespace kernel::index;

// Intrusive indexes need no storage outside the table and its records.
template <class Table> usize extra_storage(const Table &table) {
    if constexpr (requires { table.storage(); })
        return table.storage();
    return 0;
}

// Keep a bounded ordered chain while the whole mapping set is tiny.
// Promotion consumes the already sorted records in a single pass. Stay
// indexed until empty, so oscillation near the threshold cannot thrash.
template <class T, class Large, unsigned Limit> class Adaptive {
    Large tree_;
    static constexpr unsigned indexed = ~0u;
    unsigned size_{};

  public:
    using Hook = typename Large::Hook;

    T *first() const { return tree_.first(); }

    usize storage() const { return extra_storage(tree_); }

    T *lower(u64 va) const {
        if (size_ == indexed)
            return tree_.lower(va);
        if (!tree_.order.last() || tree_.order.last()->end <= va)
            return nullptr;
        auto *node = tree_.order.first();
        while (node->end <= va)
            node = node->next;
        return node;
    }

    T *lookup(u64 va) const {
        if (size_ == indexed)
            return tree_.lookup(va);
        const auto *last = tree_.order.last();
        if (!last || last->end <= va)
            return nullptr;
        auto *node = tree_.order.first();
        while (node->end <= va)
            node = node->next;
        return node->begin <= va ? node : nullptr;
    }

    u64 find(Fit fit) const {
        if (size_ == indexed)
            return tree_.find(fit);
        auto start = minimum_address;
        for (auto *node = tree_.order.first(); node; node = node->next) {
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
            tree_.order.link(item, next);
            ++size_;
            return true;
        }
        if (size_ == Limit) {
            if (!tree_.template promote<Limit>())
                return false;
            size_ = indexed;
        }
        return tree_.insert(item);
    }

    void erase(T *item) {
        if (size_ == indexed) {
            tree_.erase(item);
            if (!tree_.order.first())
                size_ = 0;
        } else {
            tree_.order.unlink(item);
            --size_;
        }
    }

    void resize(T *item, u64 end) {
        if (size_ == indexed)
            tree_.resize(item, end);
        else
            item->end = end;
    }

    bool valid() const {
        if (size_ == indexed)
            return tree_.valid();
        unsigned n = 0;
        T *previous = nullptr;
        for (auto *node = tree_.order.first(); node; node = node->next) {
            if (previous != node->previous || node->begin < Ordered<T>::before(node))
                return false;
            previous = node;
            ++n;
        }
        return n == size_ && previous == tree_.order.last();
    }
};

template <template <class> class Index, unsigned Limit> struct Small {
    template <class T> using Table = Adaptive<T, Index<T>, Limit>;
};
} // namespace bench
