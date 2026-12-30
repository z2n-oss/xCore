#pragma once

namespace kernel::index {
// Nodes live in stable table slots. Ownership stays with the slot allocator,
// so waking or cancelling an operation never needs a new allocation.
template <class T> struct Links {
    T *previous{}, *next{};
};

template <class T> struct List {
    T *first{}, *last{};

    void push(T &item) {
        item.links = {last, nullptr};
        (last ? last->links.next : first) = &item;
        last = &item;
    }

    void erase(T &item) {
        auto [previous, next] = item.links;
        (previous ? previous->links.next : first) = next;
        (next ? next->links.previous : last) = previous;
        item.links = {};
    }
};
} // namespace kernel::index
