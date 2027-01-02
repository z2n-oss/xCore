#pragma once
#include "ranges.hpp"
#include "rb_links.hpp"

namespace kernel::index {

// Page alignment leaves room for the red bit in the subtree gap summary.
template <class T> class RedBlack {
  public:
    struct Hook {
        T *parent, *child[2];
        u64 summary;
    };

    // Before promotion the enclosing index edits this chain directly.
    // Once indexed, every edit updates both the ordering and tree links.
    Ordered<T> order;

  private:
    friend class RbLinks<T, RedBlack>;
    using Links = RbLinks<T, RedBlack>;
    Links tree_;

    static Hook &data(T *p) { return p->hook; }

    static T *child(T *p, unsigned side) { return data(p).child[side]; }

    static T *parent(T *p) { return data(p).parent; }

    static unsigned tag(T *p) { return p ? data(p).summary & (page_size - 1) : 0; }

    static u64 gap(T *p) { return p ? align_down(data(p).summary) : 0; }

    static void color(T *p, bool red) {
        if (p)
            data(p).summary = gap(p) | red;
    }

    static u64 width(T *p) {
        return max(p->begin - Ordered<T>::before(p), max(gap(child(p, 0)), gap(child(p, 1))));
    }

    static void refresh(T *p) { data(p).summary = width(p) | tag(p); }

    static void gaps(T *p) {
        while (p && gap(p) != width(p)) {
            data(p).summary = width(p) | tag(p);
            p = parent(p);
        }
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
        const bool adjacent = tag(node) && (tag(child(node, 0)) || tag(child(node, 1)));
        return adjacent || a != b ? -1 : a + !tag(node);
    }

    // A perfect all-black tree can consume an ordered chain in one pass.
    static T *build(T *&cursor, unsigned count) {
        if (!count)
            return nullptr;
        auto *left = build(cursor, count / 2);
        auto *node = cursor;
        cursor = cursor->next;
        data(node) = {};
        Links::connect(node, 0, left);
        Links::connect(node, 1, build(cursor, count / 2));
        refresh(node);
        return node;
    }

  public:
    T *first() const { return order.first(); }

    void reset() {
        order.reset();
        tree_.install(nullptr);
    }

    template <unsigned Count> bool promote() {
        static_assert(Count && (Count & (Count + 1)) == 0);
        auto *cursor = order.first();
        tree_.install(build(cursor, Count));
        return true;
    }

    bool valid() const {
        T *previous = nullptr;
        return !tag(tree_.root()) && verify(tree_.root(), nullptr, previous) >= 0 &&
               previous == order.last();
    }

    T *lower(u64 va) const {
        if (order.last() && order.last()->end <= va)
            return nullptr;
        T *next = nullptr;
        for (auto *p = tree_.root(); p;) {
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
        auto *p = tree_.root();
        while (p) {
            if (va - p->begin < p->end - p->begin)
                return p;
            p = child(p, va >= p->end);
        }
        return nullptr;
    }

    u64 find(Fit fit) const {
        if (const auto found = search(tree_.root(), fit))
            return found;
        return order.tail(fit);
    }

    bool insert(T *item) {
        auto *next = lower(item->begin);
        if (next && next->begin < item->end)
            return false;
        insert_before(item, next);
        return true;
    }

    // The caller has checked the gap and supplies the same successor
    // across promotion. The ordering stays intact while the tree is built.
    void insert_before(T *item, T *next) {
        order.link(item, next);
        data(item) = {nullptr, {}, 1};
        refresh(item);
        if (!tree_.root())
            tree_.install(item);
        else if (next && !child(next, 0))
            tree_.connect(next, 0, item);
        else
            tree_.connect(item->previous, 1, item);
        gaps(next);
        gaps(parent(item));
        tree_.insert_color(item);
    }

    void resize(T *item, u64 end) {
        item->end = end;
        gaps(item->next);
    }

    void erase(T *item) {
        auto *next = item->next;
        order.unlink(item);
        gaps(next);
        tree_.erase(item, [next](T *) { return next; });
    }
};
} // namespace kernel::index
