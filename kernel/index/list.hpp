#pragma once

namespace kernel::index {
// Nodes live at stable addresses. The caller owns each node and must
// unlink it before releasing the storage. The default hook also works
// for an incomplete T, such as a list of waiters in a forward declaration.
template <class T> struct Links {
    T *previous{}, *next{};
};

template <class T, auto Hook = nullptr> struct List {
  private:
    static auto &links(auto &item) {
        if constexpr (Hook == nullptr)
            return item.links;
        else
            return item.*Hook;
    }

  public:
    T *first{}, *last{};

    // The hook is either detached or belongs to this list.
    bool contains(const T &item) const { return first == &item || links(item).previous; }

    void push(T &item) {
        links(item) = {last, nullptr};
        (last ? links(*last).next : first) = &item;
        last = &item;
    }

    void erase(T &item) {
        auto [previous, next] = links(item);
        (previous ? links(*previous).next : first) = next;
        (next ? links(*next).previous : last) = previous;
        links(item) = {};
    }
};
} // namespace kernel::index
