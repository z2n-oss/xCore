#pragma once
#include <xc/base.hpp>
#include <compare>

namespace services::fs {
using namespace xc;

// All links are relative to the mapping. Zero names the superblock and
// cannot be a tree member. Mount rebuilds these fields from durable keys.
struct Links {
    u64 child[2], count;
    unsigned height;
};

class Avl {
    u8 *base_;
    usize hook_;

    unsigned height(u64 at) const { return at ? link(at).height : 0; }

    int skew(u64 at) const {
        const auto &node = link(at);
        return int(height(node.child[1])) - int(height(node.child[0]));
    }

    void refresh(u64 at) {
        auto &node = link(at);
        node.height = 1 + max(height(node.child[0]), height(node.child[1]));
        node.count = 1 + count(node.child[0]) + count(node.child[1]);
    }

    void rotate(u64 &at, unsigned pivot) {
        auto &branch = link(at).child[pivot];
        const auto next = branch;
        branch = link(next).child[!pivot];
        link(next).child[!pivot] = at;
        refresh(at);
        at = next;
    }

    u64 extract_first(u64 &at) {
        auto &node = link(at);
        if (!node.child[0]) {
            const auto first = at;
            at = node.child[1];
            return first;
        }
        const auto first = extract_first(node.child[0]);
        balance(at);
        return first;
    }

  public:
    Avl(u8 *base, usize hook) : base_(base), hook_(hook) {}

    Links &link(u64 at) const { return *reinterpret_cast<Links *>(base_ + at + hook_); }

    u64 count(u64 at) const { return at ? link(at).count : 0; }

    void balance(u64 &at) {
        const auto delta = skew(at);
        if (delta < -1 || delta > 1) {
            const unsigned side = delta > 0;
            auto &pivot = link(at).child[side];
            if (delta * skew(pivot) < 0) {
                rotate(pivot, !side);
                refresh(pivot);
            }
            rotate(at, side);
        }
        refresh(at);
    }

    void remove(u64 &at) {
        auto &node = link(at);
        if (!node.child[0] || !node.child[1]) {
            at = node.child[!node.child[0]];
            return;
        }
        at = extract_first(node.child[1]);
        link(at) = node;
        balance(at);
    }

    // Directory cursors count complete entries, independent of page reuse.
    u64 nth(u64 at, u64 rank) const {
        while (at) {
            const auto &node = link(at);
            const auto before = count(node.child[0]);
            if (rank == before)
                return at;
            at = node.child[rank > before];
            if (rank > before)
                rank -= before + 1;
        }
        return 0;
    }

    // Resident pages are ordered by their byte offsets. A contiguous
    // left subtree contains exactly as many pages as the gap to this node.
    u64 vacancy(u64 at) const {
        u64 first = page_size;
        while (at) {
            const auto &node = link(at);
            const auto contiguous = at == first + count(node.child[0]) * page_size;
            if (contiguous)
                first = at + page_size;
            at = node.child[contiguous];
        }
        return first;
    }
};

// The projection determines ordering. Its node owns the actual storage.
// A null projection selects the page offset for the resident-page index.
template <class T, auto Projection> class Ordered {
    u8 *base_;
    u64 &head_;
    Avl tree_;

    T *item(u64 at) const { return at ? reinterpret_cast<T *>(base_ + at) : nullptr; }

    u64 ref(const T *item) const { return reinterpret_cast<const u8 *>(item) - base_; }

    auto key(u64 at) const {
        if constexpr (Projection == nullptr)
            return at;
        else
            return (item(at)->*Projection)();
    }

    bool insert(u64 &at, u64 value) {
        if (!at) {
            tree_.link(value) = {{}, 1, 1};
            at = value;
            return true;
        }
        const auto cmp = key(value) <=> key(at);
        if (std::is_eq(cmp) || !insert(tree_.link(at).child[std::is_gt(cmp)], value))
            return false;
        tree_.balance(at);
        return true;
    }

    void erase(u64 &at, u64 value) {
        if (at == value)
            return tree_.remove(at);
        erase(tree_.link(at).child[key(value) > key(at)], value);
        tree_.balance(at);
    }

    void visit(u64 at, auto &apply) const {
        if (!at)
            return;
        auto &node = tree_.link(at);
        visit(node.child[0], apply);
        apply(*item(at));
        visit(node.child[1], apply);
    }

  public:
    Ordered(u8 *base, u64 &head, usize hook) : base_(base), head_(head), tree_(base, hook) {}

    T *find(auto value) const {
        auto at = head_;
        while (at) {
            const auto cmp = value <=> key(at);
            if (std::is_eq(cmp))
                break;
            at = tree_.link(at).child[std::is_gt(cmp)];
        }
        return item(at);
    }

    [[nodiscard]] bool insert(T &node) { return insert(head_, ref(&node)); }

    void erase(T &node) { erase(head_, ref(&node)); }

    T *nth(u64 rank) const { return item(tree_.nth(head_, rank)); }

    u64 vacancy() const
        requires(Projection == nullptr)
    {
        return tree_.vacancy(head_);
    }

    void visit(auto apply) const { visit(head_, apply); }
};
} // namespace services::fs
