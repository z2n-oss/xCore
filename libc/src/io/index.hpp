#pragma once
#include <xc/heap.hpp>
#include <bit>
#include <new>

namespace xc::libc::io {
struct Description;

// A leaf owns one reference per published descriptor. An occupied null
// entry reserves a number across open IPC. Higher levels summarize fully
// occupied subtrees so lowest-free allocation never scans old high water.
class Index {
    static constexpr unsigned bits = 6, width = 1u << bits;

    struct Node {
        u64 full{};

        union {
            u64 present;
            u64 cloexec;
        };

        union {
            Node *children[width];
            Description *files[width];
        };

        static Node *create(unsigned shift) {
            auto *p = allocate_bytes(sizeof(Node), alignof(Node));
            if (!p)
                return nullptr;
            return shift ? ::new (p) Node{.present = 0, .children = {}}
                         : ::new (p) Node{.cloexec = 0, .files = {}};
        }
    };

    Node initial_;
    Node *top_ = &initial_;
    unsigned shift_{};

    static constexpr unsigned index(unsigned fd, unsigned shift = 0) {
        return (fd >> shift) & (width - 1);
    }

    static void assign(u64 &word, unsigned i, bool set) {
        const auto bit = u64{1} << i;
        word = set ? word | bit : word & ~bit;
    }

    u64 capacity() const { return u64(width) << shift_; }

    Node *leaf(unsigned fd) const {
        if (fd >= capacity())
            return nullptr;
        auto *node = top_;
        for (unsigned shift = shift_; shift; shift -= bits) {
            node = node->children[index(fd, shift)];
            if (!node)
                return nullptr;
        }
        return node;
    }

    // At most six levels for a nonnegative int. Roll back a partially
    // allocated branch on failure and prune an empty branch on close.
    bool set(Node &node, unsigned shift, unsigned fd, Description *value, bool occupied,
             bool flag) {
        const auto i = index(fd, shift);
        if (!shift) {
            node.files[i] = value;
            assign(node.cloexec, i, flag);
            assign(node.full, i, occupied);
            return true;
        }
        auto *&next = node.children[i];
        if (!next) {
            next = Node::create(shift - bits);
            if (!next)
                return false;
        }
        const bool ok = set(*next, shift - bits, fd, value, occupied, flag);
        const bool empty = shift == bits ? !next->full : !next->present;
        if (empty && next != &initial_) {
            free_bytes(next);
            next = nullptr;
        }
        assign(node.present, i, next);
        assign(node.full, i, next && next->full == ~u64{});
        return ok;
    }

    void shrink() {
        while (shift_ && top_->present == 1) {
            auto *old = top_;
            top_ = old->children[0];
            shift_ -= bits;
            free_bytes(old);
        }
    }

  public:
    constexpr Index(Description *input, Description *output, Description *error)
        : initial_{.full = 7, .cloexec = 0, .files = {input, output, error}} {}

    Index(const Index &) = delete;
    Index &operator=(const Index &) = delete;

    int available() const {
        u64 fd = 0;
        const auto *node = top_;
        if (node->full == ~u64{}) {
            fd = capacity();
        } else {
            for (unsigned shift = shift_;; shift -= bits) {
                const auto i = std::countr_zero(~node->full);
                fd |= u64(i) << shift;
                if (!shift || !node->children[i])
                    break;
                node = node->children[i];
            }
        }
        return fd <= INT32_MAX ? int(fd) : -1;
    }

    Description *get(int fd) const {
        const auto *node = fd < 0 ? nullptr : leaf(fd);
        return node ? node->files[index(fd)] : nullptr;
    }

    bool reserved(unsigned fd) const {
        const auto *node = leaf(fd);
        const auto i = index(fd);
        return node && (node->full & (u64{1} << i)) && !node->files[i];
    }

    bool cloexec(unsigned fd) const { return leaf(fd)->cloexec & (u64{1} << index(fd)); }

    void cloexec(unsigned fd, bool value) { assign(leaf(fd)->cloexec, index(fd), value); }

    [[nodiscard]] bool put(unsigned fd, Description *file, bool flag) {
        while (fd >= capacity()) {
            auto *node = Node::create(shift_ + bits);
            if (!node) {
                shrink();
                return false;
            }
            node->children[0] = top_;
            node->present = 1;
            node->full = top_->full == ~u64{};
            top_ = node;
            shift_ += bits;
        }
        if (set(*top_, shift_, fd, file, true, flag))
            return true;
        shrink();
        return false;
    }

    // Both operations require an existing entry. They never allocate.
    void publish(unsigned fd, Description *file) { leaf(fd)->files[index(fd)] = file; }

    void erase(unsigned fd) {
        (void)set(*top_, shift_, fd, nullptr, false, false);
        shrink();
    }
};
} // namespace xc::libc::io
