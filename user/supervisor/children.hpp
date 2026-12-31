#pragma once
#include <xc/heap.hpp>
#include <xc/memory.hpp>
#include <xc/ownership.hpp>
#include <xc/result.hpp>
#include <new>
#include <utility>

namespace supervision {
using namespace xc;

struct Child {
    static constexpr u32 application = ~u32{};
    u64 pid{};
    u32 image{}, unit{application};

    bool ordinary() const { return unit == application; }
};

// Only the supervisor mutates this tree. Keys are complete process IDs.
// A new generation can coexist with an older exit notification. An AVL
// node stays at the same address until that exact process is removed.
class Children {
    struct Node;
    static void dispose(Node *node);
    using Link = UniqueResource<Node *, dispose>;

    struct Node {
        Child child;
        Link branch[2];
        unsigned height{1};
    };

    Link root_;
    usize applications_{}, limit_;

    static unsigned height(const Link &node) { return node ? node->height : 0; }

    static void refresh(Node &node) {
        node.height = 1 + max(height(node.branch[0]), height(node.branch[1]));
    }

    static int skew(const Node &node) {
        return int(height(node.branch[1])) - int(height(node.branch[0]));
    }

    static void rotate(Link &root, unsigned side) {
        auto top = std::move(root->branch[side]);
        root->branch[side] = std::move(top->branch[!side]);
        refresh(*root);
        top->branch[!side] = std::move(root);
        refresh(*top);
        root = std::move(top);
    }

    static void balance(Link &root) {
        const int delta = skew(*root);
        if (delta < -1 || delta > 1) {
            const unsigned side = delta > 0;
            auto &pivot = root->branch[side];
            if (delta * skew(*pivot) < 0)
                rotate(pivot, !side);
            rotate(root, side);
        } else
            refresh(*root);
    }

    static bool insert(Link &root, Link &fresh) {
        if (!root) {
            root = std::move(fresh);
            return true;
        }
        const auto id = fresh->child.pid;
        if (id == root->child.pid || !insert(root->branch[id > root->child.pid], fresh))
            return false;
        balance(root);
        return true;
    }

    static Link first(Link &root) {
        if (!root->branch[0]) {
            auto entry = std::move(root);
            root = std::move(entry->branch[1]);
            return entry;
        }
        auto entry = first(root->branch[0]);
        balance(root);
        return entry;
    }

    static Child erase(Link &root, u64 pid) {
        if (!root)
            return {};
        if (root->child.pid != pid) {
            const auto result = erase(root->branch[pid > root->child.pid], pid);
            if (result.pid)
                balance(root);
            return result;
        }
        auto entry = std::move(root);
        if (entry->branch[0] && entry->branch[1]) {
            root = first(entry->branch[1]);
            root->branch[0] = std::move(entry->branch[0]);
            root->branch[1] = std::move(entry->branch[1]);
            balance(root);
        } else
            root = std::move(entry->branch[!entry->branch[0]]);
        return entry->child;
    }

  public:
    // An optional application quota leaves capacity for recovery services.
    explicit Children(usize limit = 0) : limit_(limit) {}

    Children(const Children &) = delete;
    Children &operator=(const Children &) = delete;

    bool empty() const { return !root_; }

    const Child *find(u64 pid) const {
        auto *node = root_.get();
        while (node && node->child.pid != pid)
            node = node->branch[pid > node->child.pid].get();
        return node ? &node->child : nullptr;
    }

    // The cursor survives removal of a previously returned process.
    const Child *next(u64 &cursor) const {
        const Child *next = nullptr;
        for (auto *node = root_.get(); node;) {
            const bool passed = node->child.pid <= cursor;
            if (!passed)
                next = &node->child;
            node = node->branch[passed].get();
        }
        if (next)
            cursor = next->pid;
        return next;
    }

    // Reserve the complete record before invoking a side-effecting start.
    // No dispatch, allocation or external callbacks during publication.
    template <class Start> [[nodiscard]] Result<u64> launch(u32 image, u32 unit, Start start) {
        if (unit == Child::application && limit_ && applications_ >= limit_)
            return std::unexpected(Status::limit);
        auto *storage = allocate_bytes(sizeof(Node), alignof(Node));
        if (!storage)
            return std::unexpected(Status::no_memory);
        Link draft{::new (storage) Node{}};
        auto pid = start();
        if (!pid)
            return std::unexpected(pid.error());
        draft->child = {*pid, image, unit};
        if (!*pid || !insert(root_, draft))
            return std::unexpected(Status::conflict);
        applications_ += unit == Child::application;
        return *pid;
    }

    [[nodiscard]] Status forked(u64 pid, u32 image) {
        const auto result =
            launch(image, Child::application, [pid]() -> Result<u64> { return pid; });
        if (result)
            return Status::ok;
        // A repeated birth still names the tracked process under pressure.
        return find(pid) ? Status::conflict : result.error();
    }

    [[nodiscard]] Child remove(u64 pid) {
        auto child = erase(root_, pid);
        applications_ -= child.pid && child.ordinary();
        return child;
    }
};

inline void Children::dispose(Node *node) {
    node->~Node();
    free_bytes(node);
}
} // namespace supervision
