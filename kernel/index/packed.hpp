#pragma once
#include <xc/detail/bytes.hpp>
#include "red_black.hpp"

namespace kernel::index {

// Bounded inline leaf. The records already carry the links needed to bulk
// promote to an intrusive tree. Split and merge need no secondary allocation.
template <class T, unsigned Limit> class Packed : public RedBlack<T> {
    using Tree = RedBlack<T>;

    struct Entry {
        u64 begin, end;
        T *node;
    };

    static constexpr unsigned indexed = ~0u;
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
    // All records belong to the caller. Forget stale entries in O(1).
    void reset() {
        Tree::reset();
        size_ = 0;
    }

    T *lower(u64 va) const {
        if (size_ == indexed)
            return Tree::lower(va);
        auto i = position(va);
        return i < size_ ? entries_[i].node : nullptr;
    }

    T *lookup(u64 va) const {
        if (size_ == indexed)
            return Tree::lookup(va);
        auto i = position(va);
        return i < size_ && entries_[i].begin <= va ? entries_[i].node : nullptr;
    }

    u64 find(Fit fit) const {
        if (size_ == indexed)
            return Tree::find(fit);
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
            this->link(item, i < size_ ? entries_[i].node : nullptr);
            if (i < size_)
                xc::detail::move_bytes(entries_ + i + 1, entries_ + i, (size_ - i) * sizeof(Entry));
            entries_[i] = {item->begin, item->end, item};
            ++size_;
            return true;
        }
        if (size_ == Limit) {
            if (!this->template promote<Limit>())
                return false;
            size_ = indexed;
        }
        return Tree::insert(item);
    }

    // Detach an inclusive run. The caller owns the nodes and can walk the
    // original forward links through last. Move an inline suffix only once.
    void erase(T *first, T *last) {
        if (size_ == indexed) {
            auto *stop = last->next;
            for (auto *item = first; item != stop;) {
                auto *next = item->next;
                Tree::erase(item);
                item = next;
            }
            if (!this->first_)
                size_ = 0;
        } else {
            this->unlink(first, last);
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
            Tree::resize(item, end);
        else {
            entries_[position(item->begin)].end = end;
            item->end = end;
        }
    }

    bool valid() const {
        if (size_ == indexed)
            return Tree::valid();
        unsigned n = 0;
        T *previous = nullptr;
        for (auto *node = this->first_; node; node = node->next) {
            if (previous != node->previous || node->begin < Ordered<T>::before(node) ||
                n >= size_ || entries_[n].node != node || entries_[n].begin != node->begin ||
                entries_[n].end != node->end)
                return false;
            previous = node;
            ++n;
        }
        return n == size_ && previous == this->last_;
    }
};
} // namespace kernel::index
