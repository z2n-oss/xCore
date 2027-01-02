#pragma once
#include "key_tree.hpp"
#include "list.hpp"

namespace kernel::index {
// A circular list gives the head a tail pointer. Only the last removal
// erases a key. An arbitrary interior cancellation touches two neighbors.
template <class T, class Index = KeyTree<T>> class WordQueues {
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
            if (item.key_hook.linked())
                keys_.replace(item, *next);
        }
        item.links = {};
    }
};
} // namespace kernel::index
