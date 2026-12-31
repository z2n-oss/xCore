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
    // A link only describes topology. The registry owns all attached
    // nodes. A private owner holds a draft or a detached node while
    // publication and removal change the tree.
    struct Node {
        Child child;
        Node *branch[2]{};
        unsigned height{1};
    };

    static_assert(__is_trivially_destructible(Node));
    using Detached = UniqueResource<Node *, free_bytes>;

    Node *root_{};
    usize applications_{}, limit_;

    static unsigned height(const Node *node) { return node ? node->height : 0; }

    static void refresh(Node &node) {
        node.height = 1 + max(height(node.branch[0]), height(node.branch[1]));
    }

    static int skew(const Node &node) {
        return int(height(node.branch[1])) - int(height(node.branch[0]));
    }

    static void rotate(Node *&root, unsigned side) {
        auto *top = root->branch[side];
        root->branch[side] = top->branch[!side];
        refresh(*root);
        top->branch[!side] = root;
        refresh(*top);
        root = top;
    }

    // Each update reports whether the subtree height changed. Only
    // that change can affect an ancestor's balance.
    static bool balance(Node *&root) {
        const auto before = root->height;
        const int delta = skew(*root);
        if (delta < -1 || delta > 1) {
            const unsigned side = delta > 0;
            auto &pivot = root->branch[side];
            if (delta * skew(*pivot) < 0)
                rotate(pivot, !side);
            rotate(root, side);
        } else
            refresh(*root);
        return before != root->height;
    }

    static bool insert(Node *&root, Detached &fresh) {
        if (!root) {
            root = fresh.release();
            return true;
        }
        const auto id = fresh->child.pid;
        return id != root->child.pid && insert(root->branch[id > root->child.pid], fresh) &&
               balance(root);
    }

    static bool first(Node *&root, Node *&entry) {
        if (root->branch[0])
            return first(root->branch[0], entry) && balance(root);
        entry = std::exchange(root, root->branch[1]);
        return true;
    }

    static bool erase(Node *&root, u64 pid, Detached &entry) {
        if (!root)
            return false;
        if (root->child.pid != pid)
            return erase(root->branch[pid > root->child.pid], pid, entry) && balance(root);
        entry.reset(root);
        if (!entry->branch[0] || !entry->branch[1]) {
            root = entry->branch[!entry->branch[0]];
            return true;
        }
        const bool shrank = first(entry->branch[1], root);
        root->branch[0] = entry->branch[0];
        root->branch[1] = entry->branch[1];
        root->height = entry->height;
        return shrank && balance(root);
    }

    static void clear(Node *node) {
        if (node) {
            clear(node->branch[0]);
            clear(node->branch[1]);
            free_bytes(node);
        }
    }

  public:
    // An optional application quota leaves capacity for recovery services.
    explicit Children(usize limit = 0) : limit_(limit) {}

    Children(const Children &) = delete;
    Children &operator=(const Children &) = delete;

    ~Children() { clear(root_); }

    bool empty() const { return !root_; }

    const Child *find(u64 pid) const {
        auto *node = root_;
        while (node && node->child.pid != pid)
            node = node->branch[pid > node->child.pid];
        return node ? &node->child : nullptr;
    }

    // The cursor survives removal of a previously returned process.
    const Child *next(u64 &cursor) const {
        const Child *next = nullptr;
        for (auto *node = root_; node;) {
            const bool passed = node->child.pid <= cursor;
            if (!passed)
                next = &node->child;
            node = node->branch[passed];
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
        Detached draft{::new (storage) Node{}};
        auto pid = start();
        if (!pid)
            return std::unexpected(pid.error());
        draft->child = {*pid, image, unit};
        if (*pid)
            insert(root_, draft);
        if (draft)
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
        Detached entry;
        erase(root_, pid, entry);
        if (!entry)
            return {};
        applications_ -= entry->child.ordinary();
        return entry->child;
    }
};

} // namespace supervision
