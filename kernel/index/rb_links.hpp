#pragma once

namespace kernel::index {
// The owner supplies embedded links, color storage and optional subtree
// summaries. It chooses keys and synchronization. Readers without ownership
// may only sample emptiness, never follow a pointer. A rotation or head
// transfer publishes a non-null replacement in one store.
template <class T, class Hooks> class RbLinks {
    T *root_{};

    static auto &data(T *p) { return Hooks::data(p); }

    static T *child(T *p, unsigned side) { return data(p).child[side]; }

    static T *parent(T *p) { return data(p).parent; }

    static unsigned side(T *p) { return child(parent(p), 1) == p; }

    static bool tag(T *p) { return Hooks::tag(p); }

    static void color(T *p, bool red) { Hooks::color(p, red); }

    void replace(T *old, T *value) {
        auto *up = parent(old);
        if (up)
            data(up).child[side(old)] = value;
        else
            install(value);
        if (value)
            data(value).parent = up;
    }

  public:
    static void connect(T *up, unsigned which, T *node) {
        data(up).child[which] = node;
        if (node)
            data(node).parent = up;
    }

  private:
    T *rotate(T *p, unsigned pivot) {
        auto *next = child(p, pivot);
        replace(p, next);
        connect(p, pivot, child(next, !pivot));
        connect(next, !pivot, p);
        if constexpr (requires { Hooks::refresh(p); }) {
            Hooks::refresh(p);
            Hooks::refresh(next);
        }
        return next;
    }

  public:
    T *root() const { return root_; }

    bool pending() const { return __atomic_load_n(&root_, __ATOMIC_ACQUIRE); }

    void install(T *node) { __atomic_store_n(&root_, node, __ATOMIC_RELEASE); }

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
        if (node == root_)
            color(node, false);
    }

  private:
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

  public:
    // The caller has copied the embedded links and metadata.
    void relocate(T *old, T *next) {
        replace(old, next);
        for (auto *p : data(next).child)
            if (p)
                data(p).parent = next;
    }

    void erase(T *item, auto successor) {
        T *x;
        T *up;
        bool removed_tag = tag(item);
        if (!child(item, 0) || !child(item, 1)) {
            x = child(item, !child(item, 0));
            up = parent(item);
            replace(item, x);
        } else {
            auto *next = successor(item);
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
            color(next, tag(item));
        }
        // Repair both the old successor path and its new subtree.
        if constexpr (requires { Hooks::refresh(up); })
            for (auto *p = up; p; p = parent(p))
                Hooks::refresh(p);
        if (!removed_tag)
            erase_color(x, up);
    }
};
} // namespace kernel::index
