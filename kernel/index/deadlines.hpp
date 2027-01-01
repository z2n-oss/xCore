#pragma once
#include "../sync.hpp"

namespace kernel::index {
// Each live thread lends its node to one CPU for the duration of a timed
// wait. Only the heap follows these links, always with its leaf lock held.
class Deadline {
    friend class DeadlineQueue;
    Deadline *parent_{}, *left_{}, *right_{};
    u64 time_{}, id_{};
    unsigned rank_{};
};

// An intrusive leftist heap. The shorter right spine has logarithmic
// length. Parent links let a remote wake remove one node synchronously
// without keeping a thread alive or touching an unrelated CPU's timers.
class alignas(64) DeadlineQueue {
    BlockingLock lock_{contention::Group::timer};
    Deadline *root_{};

    static unsigned rank(const Deadline *n) { return n ? n->rank_ : 0; }

    static bool earlier(const Deadline *a, const Deadline *b) {
        // Preserve the slot order of simultaneous timeouts. Only the
        // complete generational ID is ever returned for owner lookup.
        return a->time_ < b->time_ || (a->time_ == b->time_ && u32(a->id_) < u32(b->id_));
    }

    static void restore(Deadline &node) {
        if (rank(node.left_) < rank(node.right_)) {
            auto *left = node.left_;
            node.left_ = node.right_;
            node.right_ = left;
        }
        node.rank_ = 1 + rank(node.right_);
    }

    // Thread the right spines through parent_ and rebuild bottom-up.
    // No recursion or storage proportional to the number of waiters.
    static Deadline *merge(Deadline *a, Deadline *b) {
        Deadline *path = nullptr;
        while (a && b) {
            if (earlier(b, a)) {
                auto *old = a;
                a = b;
                b = old;
            }
            a->parent_ = path;
            path = a;
            a = a->right_;
        }
        auto *head = a ? a : b;
        while (path) {
            auto *up = path->parent_;
            path->right_ = head;
            head->parent_ = path;
            restore(*path);
            head = path;
            path = up;
        }
        if (head)
            head->parent_ = nullptr;
        return head;
    }

  public:
    void arm(Deadline &node, u64 id, u64 time) {
        BlockingGuard guard(lock_);
        if (node.rank_ || !id || time == ~u64{})
            panic("invalid timer arm");
        node.id_ = id;
        node.time_ = time;
        node.rank_ = 1;
        root_ = merge(root_, &node);
    }

    void erase(Deadline &node) {
        BlockingGuard guard(lock_);
        auto *up = node.parent_;
        auto &link = !up ? root_ : up->left_ == &node ? up->left_ : up->right_;
        if (link != &node)
            panic("missing timer");
        link = merge(node.left_, node.right_);
        if (link)
            link->parent_ = up;
        node = {};
        // A long left chain is possible, but a rank change propagates
        // only along a shortest path. Stop as soon as it is unchanged.
        for (; up; up = up->parent_) {
            const auto before = up->rank_;
            restore(*up);
            if (before == up->rank_)
                break;
        }
    }

    // Never escape the lock with a node address. The caller protects
    // the owner and revalidates the ID and wait before acting on it.
    [[nodiscard]] u64 first_time() {
        BlockingGuard guard(lock_);
        return root_ ? root_->time_ : ~u64{};
    }

    [[nodiscard]] u64 expired(u64 now) {
        BlockingGuard guard(lock_);
        return root_ && root_->time_ <= now ? root_->id_ : 0;
    }
};
} // namespace kernel::index
