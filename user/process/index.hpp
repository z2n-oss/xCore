#pragma once
#include <xc/heap.hpp>
#include <xc/memory.hpp>
#include <xc/ownership.hpp>
#include <xc/result.hpp>
#include <memory>
#include <type_traits>
#include <utility>

namespace xc {
// A single owner mutates this AVL tree. Nodes keep a stable address
// until removal of the full generation-bearing identity.
template <class T> class ProcessIndex {
    // A link only describes topology. The registry owns all attached
    // nodes. A private owner holds a draft or a detached node while
    // publication and removal change the tree.
    struct Node {
        T item;
        Node *branch[2]{};
        unsigned height{1};
    };

    static_assert(std::is_trivially_destructible_v<Node>);
    using Detached = UniqueResource<Node *, free_bytes>;

    Node *root_{};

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
        const auto id = fresh->item.pid;
        return id != root->item.pid && insert(root->branch[id > root->item.pid], fresh) &&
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
        if (root->item.pid != pid)
            return erase(root->branch[pid > root->item.pid], pid, entry) && balance(root);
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
    ProcessIndex() = default;
    ProcessIndex(const ProcessIndex &) = delete;
    ProcessIndex &operator=(const ProcessIndex &) = delete;

    ~ProcessIndex() { clear(root_); }

    bool empty() const { return !root_; }

    template <class Self> auto *find(this Self &self, u64 pid) {
        using Pointer = std::conditional_t<std::is_const_v<Self>, const Node *, Node *>;
        Pointer node = self.root_;
        while (node && node->item.pid != pid)
            node = node->branch[pid > node->item.pid];
        return node ? &node->item : nullptr;
    }

    // The cursor survives removal of a previously returned process.
    const T *next(u64 &cursor) const {
        const T *next = nullptr;
        for (auto *node = root_; node;) {
            const bool passed = node->item.pid <= cursor;
            if (!passed)
                next = &node->item;
            node = node->branch[passed];
        }
        if (next)
            cursor = next->pid;
        return next;
    }

    // Reserve the complete node before a side-effecting start. No
    // allocation or callbacks during publication.
    [[nodiscard]] Result<u64> insert(T entry, auto start) {
        auto *storage = allocate_bytes(sizeof(Node), alignof(Node));
        if (!storage)
            return std::unexpected(Status::no_memory);
        Detached draft{std::construct_at(static_cast<Node *>(storage))};
        auto pid = start();
        if (!pid)
            return std::unexpected(pid.error());
        entry.pid = *pid;
        draft->item = entry;
        if (*pid)
            insert(root_, draft);
        if (draft)
            return std::unexpected(Status::conflict);
        return *pid;
    }

    [[nodiscard]] T remove(u64 pid) {
        Detached entry;
        erase(root_, pid, entry);
        return entry ? entry->item : T{};
    }
};
} // namespace xc
