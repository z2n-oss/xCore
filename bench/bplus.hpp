#pragma once
#include <xc/detail/bytes.hpp>
#include "../kernel/index/ranges.hpp"

namespace bench {
using namespace kernel::index;

// Store contiguous arrays of high bounds and largest preceding holes. An
// ordinary lookup reads only bounds and one pointer per tree level.
template <class T, unsigned N, bool BinarySearch, template <class> class Pool, bool Chunked = false>
class BPlus {
  public:
    Ordered<T> order;

    T *first() const { return order.first(); }

  private:
    static_assert(N >= 4 && N % 2 == 0);

    struct Block {
        u64 high[N];
        void *items[N];
        u64 holes[N];
        Block *parent;
        u64 largest;
        unsigned size;
        unsigned level;

        u64 end() const { return high[size - 1]; }

        T *value(unsigned i) const { return static_cast<T *>(items[i]); }

        Block *branch(unsigned i) const { return static_cast<Block *>(items[i]); }

        unsigned position(u64 va) const {
            if constexpr (BinarySearch) {
                unsigned start = 0, length = size;
                while (length) {
                    const auto step = length / 2;
                    if (high[start + step] <= va) {
                        start += step + 1;
                        length -= step + 1;
                    } else
                        length = step;
                }
                return start;
            } else {
                unsigned i = 0;
                if constexpr (Chunked) {
                    while (i + 4 <= size && high[i + 3] <= va)
                        i += 4;
                }
                while (i < size && high[i] <= va)
                    ++i;
                return i;
            }
        }

        unsigned slot() const {
            unsigned i = 0;
            while (parent->items[i] != this)
                ++i;
            return i;
        }

        void insert_child(unsigned i, Block *b) {
            items[i] = b;
            high[i] = b->end();
            holes[i] = b->largest;
            b->parent = this;
        }

        void copy(unsigned dest, Block *from, unsigned start, unsigned count) {
            if (!count)
                return;
            xc::detail::move_bytes(high + dest, from->high + start, count * sizeof(u64));
            xc::detail::move_bytes(holes + dest, from->holes + start, count * sizeof(u64));
            xc::detail::move_bytes(items + dest, from->items + start, count * sizeof(void *));
            if (from != this) {
                for (unsigned i = dest; i < dest + count; ++i)
                    if (level)
                        branch(i)->parent = this;
                    else
                        value(i)->hook.block = this;
            }
        }

        void open(unsigned i) {
            copy(i + 1, this, i, size - i);
            ++size;
        }

        void erase(unsigned i) {
            --size;
            copy(i, this, i + 1, size - i);
        }

        void refresh() {
            u64 widest = 0;
            for (unsigned i = 0; i < size; ++i)
                widest = max(widest, holes[i]);
            largest = widest;
        }
    };

    static inline Pool<Block> pool_;
    Block *root_{};

    static void propagate(Block *b) {
        for (;;) {
            b->refresh();
            auto *up = b->parent;
            if (!up)
                return;
            const auto i = b->slot();
            if (up->high[i] == b->end() && up->holes[i] == b->largest)
                return;
            up->insert_child(i, b);
            b = up;
        }
    }

    // Reserve every sibling and a possible replacement root before changing
    // the path. A failed allocation leaves the existing tree untouched.
    static Block *reserve(Block *node) {
        Block *spare = nullptr;
        for (;;) {
            auto *b = pool_.take();
            if (!b) {
                while (spare) {
                    auto *next = spare->parent;
                    pool_.put(spare);
                    spare = next;
                }
                return nullptr;
            }
            b->parent = spare;
            spare = b;
            if (!node)
                return spare;
            node = node->parent;
            if (node && node->size < N)
                return spare;
        }
    }

    Block *split(Block *b, Block *spare) {
        auto *right = spare;
        spare = spare->parent;
        if (!b->parent) {
            root_ = spare;
            root_->parent = nullptr;
            root_->level = b->level + 1;
            root_->size = 1;
            root_->insert_child(0, b);
        } else if (b->parent->size == N)
            split(b->parent, spare);
        auto *up = b->parent;
        const auto pos = b->slot();
        right->level = b->level;
        right->size = N / 2;
        right->copy(0, b, N / 2, N / 2);
        b->size = N / 2;
        b->refresh();
        right->refresh();
        up->open(pos + 1);
        up->insert_child(pos, b);
        up->insert_child(pos + 1, right);
        up->refresh();
        return right;
    }

    // Borrow from a full sibling or merge two half blocks. Only the changed
    // path needs new gap summaries.
    void rebalance(Block *b) {
        while (b->parent && b->size < N / 2) {
            auto *up = b->parent;
            const auto index = b->slot();
            const auto pos = index ? index - 1 : 0;
            auto *left = up->branch(pos);
            auto *right = up->branch(pos + 1);
            if (left->size + right->size <= N) {
                left->copy(left->size, right, 0, right->size);
                left->size += right->size;
                left->refresh();
                up->insert_child(pos, left);
                up->erase(pos + 1);
                pool_.put(right);
                b = up;
            } else {
                if (b == left) {
                    left->copy(left->size, right, 0, 1);
                    ++left->size;
                    right->erase(0);
                } else {
                    right->open(0);
                    right->copy(0, left, left->size - 1, 1);
                    --left->size;
                }
                left->refresh();
                right->refresh();
                up->insert_child(pos, left);
                up->insert_child(pos + 1, right);
                propagate(up);
                return;
            }
        }
        if (b == root_ && (b->size == 0 || (b->level && b->size == 1))) {
            root_ = b->size ? b->branch(0) : nullptr;
            if (root_)
                root_->parent = nullptr;
            pool_.put(b);
        } else
            propagate(b);
    }

    static void update_gap(T *value) {
        if (!value)
            return;
        auto *b = value->hook.block;
        const auto i = b->position(value->begin);
        b->holes[i] = value->begin - Ordered<T>::before(value);
        propagate(b);
    }

    static u64 search(const Block *block, Fit fit) {
        for (unsigned i = 0; i < block->size; ++i) {
            if (block->holes[i] < fit.bytes || block->high[i] <= fit.minimum)
                continue;
            if (block->level) {
                if (auto result = search(block->branch(i), fit))
                    return result;
            } else {
                const auto bound = block->value(i)->begin;
                if (auto result = fit.between(bound - block->holes[i], bound))
                    return result;
            }
        }
        return 0;
    }

    static bool verify(Block *b, Block *parent, T *&previous) {
        if (b->size > N || b->size < (parent ? N / 2 : b->level ? 2u : 1u) || b->parent != parent)
            return false;
        u64 largest = 0;
        for (unsigned i = 0; i < b->size; ++i) {
            if (b->level) {
                auto *sub = b->branch(i);
                if (sub->level + 1 != b->level || !verify(sub, b, previous) ||
                    b->high[i] != sub->end() || b->holes[i] != sub->largest)
                    return false;
            } else {
                auto *value = b->value(i);
                if (value->hook.block != b || value->end != b->high[i] ||
                    value->previous != previous || value->begin < Ordered<T>::before(value) ||
                    value->begin - Ordered<T>::before(value) != b->holes[i])
                    return false;
                previous = value;
            }
            largest = max(largest, b->holes[i]);
        }
        return largest == b->largest;
    }

    static usize blocks(const Block *b) {
        usize n = 1;
        if (b->level)
            for (unsigned i = 0; i < b->size; ++i)
                n += blocks(b->branch(i));
        return n;
    }

  public:
    struct Hook {
        Block *block;
    };

    usize storage() const { return root_ ? sizeof(Block) * blocks(root_) : 0; }

    template <unsigned Count> bool promote() {
        static_assert(Count <= N);
        auto *b = pool_.take();
        if (!b)
            return false;
        b->size = Count;
        b->level = 0;
        b->parent = nullptr;
        unsigned pos = 0;
        for (auto *node = order.first(); node; node = node->next) {
            b->items[pos] = node;
            b->high[pos] = node->end;
            b->holes[pos] = node->begin - Ordered<T>::before(node);
            node->hook.block = b;
            ++pos;
        }
        b->refresh();
        root_ = b;
        return true;
    }

    bool valid() const {
        T *previous = nullptr;
        return (!root_ || verify(root_, nullptr, previous)) && previous == order.last();
    }

    T *lower(u64 va) const {
        auto *b = root_;
        if (!b || va >= b->end())
            return nullptr;
        while (b->level)
            b = b->branch(b->position(va));
        return b->value(b->position(va));
    }

    T *lookup(u64 va) const {
        auto *p = lower(va);
        return p && p->begin <= va ? p : nullptr;
    }

    u64 find(Fit fit) const {
        if (root_ && root_->largest >= fit.bytes)
            if (auto result = search(root_, fit))
                return result;
        return order.tail(fit);
    }

    bool insert(T *item) {
        auto *b = root_;
        unsigned pos = 0;
        if (!b) {
            b = pool_.take();
            if (!b)
                return false;
            b->size = b->level = 0;
            b->parent = nullptr;
            root_ = b;
        } else if (item->begin >= b->end()) {
            b = order.last()->hook.block;
            pos = b->size;
        } else {
            while (b->level)
                b = b->branch(b->position(item->begin));
            pos = b->position(item->begin);
            if (b->value(pos)->begin < item->end)
                return false;
        }
        if (b->size == N) {
            auto *spare = reserve(b);
            if (!spare)
                return false;
            auto *right = split(b, spare);
            if (pos >= N / 2) {
                b = right;
                pos -= N / 2;
            }
        }
        auto *next = pos == b->size ? nullptr : b->value(pos);
        order.link(item, next);
        b->open(pos);
        b->items[pos] = item;
        b->high[pos] = item->end;
        b->holes[pos] = item->begin - Ordered<T>::before(item);
        if (next)
            b->holes[pos + 1] = next->begin - item->end;
        item->hook.block = b;
        propagate(b);
        return true;
    }

    void erase(T *item) {
        auto *b = item->hook.block;
        const auto pos = b->position(item->begin);
        order.unlink(item);
        b->erase(pos);
        if (pos < b->size)
            b->holes[pos] = item->next->begin - Ordered<T>::before(item->next);
        else
            update_gap(item->next);
        rebalance(b);
    }

    void resize(T *item, u64 end) {
        auto *b = item->hook.block;
        const auto pos = b->position(item->begin);
        item->end = end;
        b->high[pos] = end;
        if (pos + 1 < b->size)
            b->holes[pos + 1] = item->next->begin - end;
        else
            update_gap(item->next);
        propagate(b);
    }
};
} // namespace bench
