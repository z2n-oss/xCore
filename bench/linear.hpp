#pragma once
#include "../kernel/index/ranges.hpp"
#include <vector>
#include <algorithm>

namespace bench {
using namespace kernel::index;

// Both controls keep ordered neighbors, the same object payload and a
// constant-time append shortcut. The vector additionally packs the bounds.
template <class T> struct List {
    Ordered<T> order;

    T *first() const { return order.first(); }

    struct Hook {};

    T *lower(u64 va) const {
        auto *item = order.first();
        if (order.last() && order.last()->end <= va)
            return nullptr;
        while (item && item->end <= va)
            item = item->next;
        return item;
    }

    T *lookup(u64 va) const {
        auto *item = lower(va);
        return item && item->begin <= va ? item : nullptr;
    }

    u64 find(Fit fit) const {
        auto start = minimum_address;
        for (auto *node = order.first(); node; node = node->next) {
            if (auto result = fit.between(start, node->begin))
                return result;
            start = node->end;
        }
        return fit.between(start, end_address);
    }

    bool insert(T *item) {
        auto *next = lower(item->begin);
        if (next && next->begin < item->end)
            return false;
        order.link(item, next);
        return true;
    }

    void erase(T *item) { order.unlink(item); }

    void resize(T *item, u64 end) { item->end = end; }

    bool valid() const { return true; }
};

template <class T> class Flat {
    Ordered<T> order;

    struct Entry {
        u64 begin, end;
        T *item;
    };

    std::vector<Entry> items_;

    usize position(u64 address) const {
        if (items_.empty() || items_.back().end <= address)
            return items_.size();
        return std::lower_bound(items_.begin(), items_.end(), address,
                                [](const Entry &entry, u64 va) { return entry.end <= va; }) -
               items_.begin();
    }

  public:
    T *first() const { return order.first(); }

    struct Hook {};

    T *lower(u64 va) const {
        auto i = position(va);
        return i < items_.size() ? items_[i].item : nullptr;
    }

    T *lookup(u64 va) const {
        auto i = position(va);
        return i < items_.size() && items_[i].begin <= va ? items_[i].item : nullptr;
    }

    u64 find(Fit fit) const {
        auto start = minimum_address;
        for (const auto &node : items_) {
            if (auto result = fit.between(start, node.begin))
                return result;
            start = node.end;
        }
        return fit.between(start, end_address);
    }

    bool insert(T *item) {
        auto i = position(item->begin);
        auto *next = i < items_.size() ? items_[i].item : nullptr;
        if (next && next->begin < item->end)
            return false;
        items_.insert(items_.begin() + i, {item->begin, item->end, item});
        order.link(item, next);
        return true;
    }

    void erase(T *item) {
        items_.erase(items_.begin() + position(item->begin));
        order.unlink(item);
    }

    void resize(T *item, u64 end) {
        items_[position(item->begin)].end = end;
        item->end = end;
    }

    usize storage() const { return items_.capacity() * sizeof(Entry); }

    bool valid() const { return true; }
};
} // namespace bench
