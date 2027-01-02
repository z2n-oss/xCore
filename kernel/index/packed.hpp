#pragma once
#include <xc/detail/bytes.hpp>
#include "red_black.hpp"

namespace kernel::index {

// Bounded inline leaf. The records already carry the links needed to bulk
// promote to an intrusive tree. Split and merge need no secondary allocation.
template <class T, unsigned Limit> class Packed {
    using Tree = RedBlack<T>;

    struct Entry {
        u64 begin, end;
        T *node;
    };

    static constexpr unsigned indexed = ~0u;
    Tree tree_;
    unsigned size_{};
    Entry entries_[Limit];

    unsigned position(u64 va) const {
        if (!size_ || entries_[size_ - 1].end <= va)
            return size_;
        unsigned i = 0;
        // Exclude the last entry, already known to be above va.
        unsigned len = size_ - 1;
        while (len) {
            const auto step = len / 2;
            if (entries_[i + step].end <= va) {
                i += step + 1;
                len -= step + 1;
            } else
                len = step;
        }
        return i;
    }

  public:
    using Hook = typename Tree::Hook;

    T *first() const { return tree_.first(); }

    // All records belong to the caller. Forget stale entries in O(1).
    void reset() {
        tree_.reset();
        size_ = 0;
    }

    T *lower(u64 va) const {
        if (size_ == indexed)
            return tree_.lower(va);
        auto i = position(va);
        return i < size_ ? entries_[i].node : nullptr;
    }

    T *lookup(u64 va) const {
        if (size_ == indexed)
            return tree_.lookup(va);
        auto i = position(va);
        return i < size_ && entries_[i].begin <= va ? entries_[i].node : nullptr;
    }

    u64 find(Fit fit) const {
        if (size_ == indexed)
            return tree_.find(fit);
        auto start = minimum_address;
        for (unsigned i = 0; i < size_; ++i) {
            if (auto found = fit.between(start, entries_[i].begin))
                return found;
            start = entries_[i].end;
        }
        return fit.between(start, end_address);
    }

    bool insert(T *item) {
        if (size_ < Limit) {
            const auto i = position(item->begin);
            if (i < size_ && entries_[i].begin < item->end)
                return false;
            tree_.order.link(item, i < size_ ? entries_[i].node : nullptr);
            if (i < size_)
                xc::detail::move_bytes(entries_ + i + 1, entries_ + i, (size_ - i) * sizeof(Entry));
            entries_[i] = {item->begin, item->end, item};
            ++size_;
            return true;
        }
        // Check the insertion point before promotion. A rejected edit
        // leaves both the inline representation and every hook untouched.
        auto *next = lower(item->begin);
        if (next && next->begin < item->end)
            return false;
        if (size_ == Limit) {
            tree_.template promote<Limit>();
            size_ = indexed;
        }
        tree_.insert_before(item, next);
        return true;
    }

    // Detach an inclusive run. The caller owns the nodes and can walk the
    // original forward links through last. Move an inline suffix only once.
    void erase(T *first, T *last) {
        if (size_ == indexed) {
            auto *stop = last->next;
            for (auto *item = first; item != stop;) {
                auto *next = item->next;
                tree_.erase(item);
                item = next;
            }
            if (!tree_.first())
                size_ = 0;
        } else {
            tree_.order.unlink(first, last);
            const auto i = position(first->begin);
            const auto after = first == last ? i + 1 : position(last->end);
            if (after < size_)
                xc::detail::move_bytes(entries_ + i, entries_ + after,
                                       (size_ - after) * sizeof(Entry));
            size_ -= after - i;
        }
    }

    void erase(T *item) { erase(item, item); }

    void resize(T *item, u64 end) {
        if (size_ == indexed)
            tree_.resize(item, end);
        else {
            entries_[position(item->begin)].end = end;
            item->end = end;
        }
    }

    bool valid() const {
        if (size_ == indexed)
            return tree_.valid();
        unsigned n = 0;
        T *previous = nullptr;
        for (auto *node = first(); node; node = node->next) {
            if (previous != node->previous || node->begin < Ordered<T>::before(node) ||
                n >= size_ || entries_[n].node != node || entries_[n].begin != node->begin ||
                entries_[n].end != node->end)
                return false;
            previous = node;
            ++n;
        }
        return n == size_ && previous == tree_.order.last();
    }
};
} // namespace kernel::index
