#pragma once
#include "list.hpp"
#include <xc/base.hpp>

namespace kernel::index {
// Only FIFO heads are indexed. The owner serializes all mutations.
// After translation retirement an unmapper may sample the root for
// emptiness without acquiring the queue. It cannot follow that pointer.
template <class T> class WaitTree {
  public:
    struct Hook {
        xc::u64 key{};
        T *parent{}, *child[2]{};
        unsigned height{};

        bool linked() const { return height != 0; }
    };

  private:
    T *root_{};

    static unsigned height(const T *item) { return item ? item->word_hook.height : 0; }

    static int skew(const Hook &node) {
        return int(height(node.child[1])) - int(height(node.child[0]));
    }

    static void refresh(Hook &node) {
        node.height = 1 + xc::max(height(node.child[0]), height(node.child[1]));
    }

    static void link(T &parent, bool side, T *child) {
        parent.word_hook.child[side] = child;
        if (child)
            child->word_hook.parent = &parent;
    }

    void replace_child(T &item, T *child) {
        if (auto *parent = item.word_hook.parent)
            link(*parent, parent->word_hook.child[1] == &item, child);
        else {
            if (child)
                child->word_hook.parent = nullptr;
            __atomic_store_n(&root_, child, __ATOMIC_RELEASE);
        }
    }

    T *rotate(T &item, bool side) {
        auto *top = item.word_hook.child[side];
        replace_child(item, top);
        link(item, side, top->word_hook.child[!side]);
        link(*top, !side, &item);
        refresh(item.word_hook);
        refresh(top->word_hook);
        return top;
    }

    void balance(T *item) {
        while (item) {
            auto &node = item->word_hook;
            const auto before = node.height;
            const int delta = skew(node);
            if (delta < -1 || delta > 1) {
                const bool side = delta > 0;
                auto *pivot = node.child[side];
                if (skew(pivot->word_hook) * delta < 0)
                    rotate(*pivot, !side);
                item = rotate(*item, side);
            } else
                refresh(node);
            if (before == item->word_hook.height)
                break;
            item = item->word_hook.parent;
        }
    }

  public:
    WaitTree() = default;
    WaitTree(const WaitTree &) = delete;
    WaitTree &operator=(const WaitTree &) = delete;

    bool pending() const { return __atomic_load_n(&root_, __ATOMIC_ACQUIRE); }

    T *find(xc::u64 key) const {
        auto *item = root_;
        while (item && item->word_hook.key != key)
            item = item->word_hook.child[key > item->word_hook.key];
        return item;
    }

    T *lower(xc::u64 key) const {
        T *best{};
        for (auto *item = root_; item;) {
            const bool right = item->word_hook.key < key;
            if (!right)
                best = item;
            item = item->word_hook.child[right];
        }
        return best;
    }

    // A duplicate joins the existing FIFO without editing the tree.
    T *insert(xc::u64 key, T &item) {
        T *parent{};
        bool right{};
        for (auto *cur = root_; cur;) {
            if (key == cur->word_hook.key)
                return cur;
            parent = cur;
            right = key > cur->word_hook.key;
            cur = cur->word_hook.child[right];
        }
        item.word_hook = {.key = key, .parent = parent, .height = 1};
        if (parent) {
            parent->word_hook.child[right] = &item;
            balance(parent);
        } else
            __atomic_store_n(&root_, &item, __ATOMIC_RELEASE);
        return &item;
    }

    // Move topology to a new FIFO head without a second search or rotation.
    void replace(T &old, T &next) {
        next.word_hook = old.word_hook;
        replace_child(old, &next);
        for (auto *child : next.word_hook.child)
            if (child)
                child->word_hook.parent = &next;
        old.word_hook.height = 0;
    }

    void erase(T &item) {
        auto &node = item.word_hook;
        auto *start = node.parent;
        if (!node.child[0] || !node.child[1]) {
            replace_child(item, node.child[0] ? node.child[0] : node.child[1]);
            node.height = 0;
        } else {
            // Detach the successor before copying the remaining links.
            auto *next = node.child[1];
            while (next->word_hook.child[0])
                next = next->word_hook.child[0];
            const auto next_key = next->word_hook.key;
            start = next->word_hook.parent;
            replace_child(*next, next->word_hook.child[1]);
            replace(item, *next);
            next->word_hook.key = next_key;
            if (start == &item)
                start = next;
        }
        balance(start);
    }
};

// A circular list gives the head a tail pointer. Only the last removal
// erases a key. An arbitrary interior cancellation touches two neighbors.
template <class T, class Index = WaitTree<T>> class WordQueues {
    Index keys_;

  public:
    bool pending() const { return keys_.pending(); }

    T *find(xc::u64 key) const { return keys_.find(key); }

    T *lower(xc::u64 key) const { return keys_.lower(key); }

    [[nodiscard]] bool push(xc::u64 key, T &item) {
        auto *head = keys_.insert(key, item);
        if (!head)
            return false;
        if (head == &item)
            item.links = {&item, &item};
        else {
            auto *tail = head->links.previous;
            item.links = {tail, head};
            tail->links.next = &item;
            head->links.previous = &item;
        }
        return true;
    }

    // Splice a preflighted prefix in one tree update. A delivery can
    // recycle its own links immediately, including on another CPU.
    template <class Deliver> void consume(T &first, T &last, Deliver deliver) {
        auto *after = last.links.next;
        if (after == &first)
            keys_.erase(first);
        else {
            auto *tail = first.links.previous;
            tail->links.next = after;
            after->links.previous = tail;
            keys_.replace(first, *after);
        }
        last.links.next = nullptr;
        for (auto *item = &first; item;) {
            auto *next = item->links.next;
            item->links = {};
            deliver(*item);
            item = next;
        }
    }

    void erase(T &item) {
        auto [prev, next] = item.links;
        if (next == &item)
            keys_.erase(item);
        else {
            prev->links.next = next;
            next->links.previous = prev;
            if (item.word_hook.linked())
                keys_.replace(item, *next);
        }
        item.links = {};
    }
};
} // namespace kernel::index
