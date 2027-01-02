#pragma once
#include "rb_links.hpp"
#include <xc/base.hpp>

namespace kernel::index {
// One intrusive entry per distinct key. Owners serialize mutation and
// lookup. An unclaimed reader may only sample emptiness.
template <class T> class KeyTree {
  public:
    struct Hook {
        xc::u64 key{};
        T *parent{}, *child[2]{};
        bool red{}, active{};

        bool linked() const { return active; }
    };

  private:
    friend class RbLinks<T, KeyTree>;
    RbLinks<T, KeyTree> tree_;

    static Hook &data(T *node) { return node->key_hook; }

    static bool tag(T *node) { return node && data(node).red; }

    static void color(T *node, bool red) {
        if (node)
            data(node).red = red;
    }

  public:
    KeyTree() = default;
    KeyTree(const KeyTree &) = delete;
    KeyTree &operator=(const KeyTree &) = delete;

    bool pending() const { return tree_.pending(); }

    T *find(xc::u64 key) const {
        auto *item = tree_.root();
        while (item && item->key_hook.key != key)
            item = item->key_hook.child[key > item->key_hook.key];
        return item;
    }

    T *lower(xc::u64 key) const {
        T *best{};
        for (auto *item = tree_.root(); item;) {
            const bool right = item->key_hook.key < key;
            if (!right)
                best = item;
            item = item->key_hook.child[right];
        }
        return best;
    }

    // Duplicate keys return the current entry without changing either hook.
    T *insert(xc::u64 key, T &item) {
        T *parent{};
        bool right{};
        for (auto *cur = tree_.root(); cur;) {
            if (key == cur->key_hook.key)
                return cur;
            parent = cur;
            right = key > cur->key_hook.key;
            cur = cur->key_hook.child[right];
        }
        item.key_hook = {.key = key, .red = parent != nullptr, .active = true};
        if (parent) {
            tree_.connect(parent, right, &item);
            tree_.insert_color(&item);
        } else
            tree_.install(&item);
        return &item;
    }

    // Move topology to the replacement without a second search or rotation.
    void replace(T &old, T &next) {
        next.key_hook = old.key_hook;
        tree_.relocate(&old, &next);
        old.key_hook.active = false;
    }

    void erase(T &item) {
        tree_.erase(&item, [](T *node) {
            auto *next = data(node).child[1];
            while (data(next).child[0])
                next = data(next).child[0];
            return next;
        });
        item.key_hook.active = false;
    }
};
} // namespace kernel::index
