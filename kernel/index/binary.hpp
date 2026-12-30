#pragma once
#include "ranges.hpp"

namespace kernel::index {

// Intrusive AVL and red-black trees share the same search, gap augmentation,
// rotation, and successor transplant. All ranges are page-aligned. The low
// bits of the gap carry the AVL height or the red-black color.
template <class T, bool Avl> class Binary : public Ordered<T> {
  public:
    struct Hook {
        T *parent, *child[2];
        u64 summary;
    };

  private:
    T *root_{};

    static Hook &data(T *p) { return p->hook; }

    static T *child(T *p, unsigned side) { return data(p).child[side]; }

    static T *parent(T *p) { return data(p).parent; }

    static unsigned side(T *p) { return child(parent(p), 1) == p; }

    static unsigned tag(T *p) { return p ? data(p).summary & (page_size - 1) : 0; }

    static u64 gap(T *p) { return p ? align_down(data(p).summary) : 0; }

    static void color(T *p, bool red) {
        if (p)
            data(p).summary = gap(p) | red;
    }

    static u64 width(T *p) {
        return max(p->begin - Ordered<T>::before(p), max(gap(child(p, 0)), gap(child(p, 1))));
    }

    static unsigned height(T *p) { return 1 + max(tag(child(p, 0)), tag(child(p, 1))); }

    static void refresh(T *p) { data(p).summary = width(p) | (Avl ? height(p) : tag(p)); }

    static void gaps(T *p) {
        while (p && gap(p) != width(p)) {
            data(p).summary = width(p) | tag(p);
            p = parent(p);
        }
    }

    void replace(T *old, T *value) {
        auto *up = parent(old);
        if (up)
            data(up).child[side(old)] = value;
        else
            root_ = value;
        if (value)
            data(value).parent = up;
    }

    static void connect(T *up, unsigned which, T *node) {
        data(up).child[which] = node;
        if (node)
            data(node).parent = up;
    }

    T *rotate(T *p, unsigned pivot) {
        auto *next = child(p, pivot);
        replace(p, next);
        connect(p, pivot, child(next, !pivot));
        connect(next, !pivot, p);
        refresh(p);
        refresh(next);
        return next;
    }

    void balance(T *p) {
        while (p) {
            auto *a = child(p, 0);
            auto *b = child(p, 1);
            const int diff = int(tag(a)) - int(tag(b));
            if (diff > 1 || diff < -1) {
                const auto dir = unsigned(diff < 0);
                auto *heavy = child(p, dir);
                if (tag(child(heavy, !dir)) > tag(child(heavy, dir)))
                    rotate(heavy, !dir);
                p = rotate(p, dir);
            } else {
                refresh(p);
            }
            p = parent(p);
        }
    }

    void insert_color(T *node) {
        while (tag(parent(node))) {
            auto *up = parent(node);
            auto *grand = parent(up);
            const auto direction = side(up);
            auto *uncle = child(grand, !direction);
            if (tag(uncle)) {
                color(uncle, false);
                color(up, false);
                color(grand, true);
                node = grand;
            } else {
                if (side(node) != direction)
                    up = rotate(up, !direction);
                color(up, false);
                color(grand, true);
                rotate(grand, direction);
                break;
            }
        }
        color(root_, false);
    }

    void erase_color(T *p, T *up) {
        while (p != root_ && !tag(p)) {
            const auto direction = unsigned(child(up, 0) == p);
            auto *sibling = child(up, direction);
            if (tag(sibling)) {
                color(sibling, false);
                color(up, true);
                rotate(up, direction);
                sibling = child(up, direction);
            }
            if (!tag(child(sibling, direction)) && !tag(child(sibling, !direction))) {
                color(sibling, true);
                p = up;
                up = parent(p);
                continue;
            }
            if (!tag(child(sibling, direction))) {
                color(child(sibling, !direction), false);
                color(sibling, true);
                sibling = rotate(sibling, !direction);
            }
            color(sibling, tag(up));
            color(up, false);
            color(child(sibling, direction), false);
            rotate(up, direction);
            return;
        }
        color(p, false);
    }

    static u64 search(T *node, Fit fit) {
        while (node && gap(node) >= fit.bytes) {
            if (node->begin >= fit.minimum) {
                auto *left = child(node, 0);
                if (gap(left) >= fit.bytes)
                    if (const auto found = search(left, fit))
                        return found;
                if (const auto found = fit.between(Ordered<T>::before(node), node->begin))
                    return found;
            }
            node = child(node, 1);
        }
        return 0;
    }

    static int verify(T *node, T *up, T *&previous) {
        if (!node)
            return 0;
        const auto a = verify(child(node, 0), node, previous);
        if (a < 0 || gap(node) != width(node) || parent(node) != up || node->previous != previous ||
            (previous && previous->end > node->begin))
            return -1;
        previous = node;
        const auto b = verify(child(node, 1), node, previous);
        if (b < 0)
            return -1;
        if constexpr (Avl)
            return a - b <= 1 && b - a <= 1 && tag(node) == height(node) ? int(tag(node)) : -1;
        const bool adjacent = tag(node) && (tag(child(node, 0)) || tag(child(node, 1)));
        return adjacent || a != b ? -1 : a + !tag(node);
    }

  public:
    void reset() { this->first_ = this->last_ = root_ = nullptr; }

    template <unsigned Count> bool promote() {
        static_assert((Count & (Count + 1)) == 0);
        auto *cursor = this->first_;
        const auto build = [&](this auto &&self, unsigned count) -> T * {
            if (!count)
                return nullptr;
            auto *left = self(count / 2);
            auto *node = cursor;
            cursor = cursor->next;
            data(node) = {};
            connect(node, 0, left);
            connect(node, 1, self(count / 2));
            refresh(node);
            return node;
        };
        root_ = build(Count);
        return true;
    }

    bool valid() const {
        T *previous = nullptr;
        return (Avl || !tag(root_)) && verify(root_, nullptr, previous) >= 0 &&
               previous == this->last_;
    }

    T *lower(u64 va) const {
        if (this->last_ && this->last_->end <= va)
            return nullptr;
        T *next = nullptr;
        for (auto *p = root_; p;) {
            if (p->end <= va)
                p = child(p, 1);
            else {
                next = p;
                if (p->begin <= va)
                    break;
                p = child(p, 0);
            }
        }
        return next;
    }

    T *lookup(u64 va) const {
        auto *p = root_;
        while (p) {
            if (va - p->begin < p->end - p->begin)
                return p;
            p = child(p, va >= p->end);
        }
        return nullptr;
    }

    u64 find(Fit fit) const {
        if (const auto found = search(root_, fit))
            return found;
        return this->tail(fit);
    }

    bool insert(T *item) {
        auto *next = lower(item->begin);
        if (next && next->begin < item->end)
            return false;
        this->link(item, next);
        data(item) = {nullptr, {}, 1};
        refresh(item);
        if (!root_)
            root_ = item;
        else if (next && !child(next, 0))
            connect(next, 0, item);
        else
            connect(item->previous, 1, item);
        gaps(next);
        if constexpr (Avl)
            balance(parent(item));
        else {
            gaps(parent(item));
            insert_color(item);
        }
        return true;
    }

    void resize(T *item, u64 end) {
        item->end = end;
        gaps(item->next);
    }

    void erase(T *item) {
        auto *next = item->next;
        this->unlink(item);
        gaps(next);
        T *x;
        T *up;
        unsigned removed_tag = tag(item);
        if (!child(item, 0) || !child(item, 1)) {
            x = child(item, !child(item, 0));
            up = parent(item);
            replace(item, x);
        } else {
            // A right subtree always has an in-order successor. Check
            // the intrusive list before using it for the transplant.
            if (!next) [[unlikely]]
                __builtin_trap();
            removed_tag = tag(next);
            x = child(next, 1);
            up = parent(next);
            if (up == item)
                up = next;
            else {
                replace(next, x);
                connect(next, 1, child(item, 1));
            }
            replace(item, next);
            connect(next, 0, child(item, 0));
            data(next).summary = data(item).summary;
        }
        if constexpr (Avl)
            balance(up);
        else {
            // Repair both the old successor path and its new subtree.
            for (auto *p = up; p; p = parent(p))
                refresh(p);
            if (!removed_tag)
                erase_color(x, up);
        }
    }

    usize storage() const { return 0; }
};
template <class T> using Avl = Binary<T, true>;
template <class T> using RedBlack = Binary<T, false>;
} // namespace kernel::index
