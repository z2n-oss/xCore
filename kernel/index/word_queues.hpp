#pragma once
#include "list.hpp"
#include "rb_links.hpp"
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
        bool red{}, active{};

        bool linked() const { return active; }
    };

  private:
    friend class RbLinks<T, WaitTree>;
    RbLinks<T, WaitTree> tree_;

    static Hook &data(T *node) { return node->word_hook; }

    static bool tag(T *node) { return node && data(node).red; }

    static void color(T *node, bool red) {
        if (node)
            data(node).red = red;
    }

  public:
    WaitTree() = default;
    WaitTree(const WaitTree &) = delete;
    WaitTree &operator=(const WaitTree &) = delete;

    bool pending() const { return tree_.pending(); }

    T *find(xc::u64 key) const {
        auto *item = tree_.root();
        while (item && item->word_hook.key != key)
            item = item->word_hook.child[key > item->word_hook.key];
        return item;
    }

    T *lower(xc::u64 key) const {
        T *best{};
        for (auto *item = tree_.root(); item;) {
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
        for (auto *cur = tree_.root(); cur;) {
            if (key == cur->word_hook.key)
                return cur;
            parent = cur;
            right = key > cur->word_hook.key;
            cur = cur->word_hook.child[right];
        }
        item.word_hook = {.key = key, .red = parent != nullptr, .active = true};
        if (parent) {
            tree_.connect(parent, right, &item);
            tree_.insert_color(&item);
        } else
            tree_.install(&item);
        return &item;
    }

    // Move topology to the new FIFO head without a second search or rotation.
    void replace(T &old, T &next) {
        next.word_hook = old.word_hook;
        tree_.relocate(&old, &next);
        old.word_hook.active = false;
    }

    void erase(T &item) {
        tree_.erase(&item, [](T *node) {
            auto *next = data(node).child[1];
            while (data(next).child[0])
                next = data(next).child[0];
            return next;
        });
        item.word_hook.active = false;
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
