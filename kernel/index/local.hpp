#pragma once
#include "list.hpp"
#include <xc/base.hpp>

namespace kernel::index {
using namespace xc;

// Multiple senders can notify one owner. The caller holds a reference to
// a posted slot until its owner consumes it. A repeated signal coalesces.
// A concurrent post belongs either to this exchange or to the next drain.
template <unsigned N> class alignas(64) Signals {
    static_assert(N && __atomic_always_lock_free(sizeof(u64), nullptr));
    u64 bits_[(N + 63) / 64]{};

  public:
    bool post(unsigned slot) {
        const u64 mask = 1ull << (slot % 64);
        return !(__atomic_fetch_or(&bits_[slot / 64], mask, __ATOMIC_SEQ_CST) & mask);
    }

    bool erase(unsigned slot) {
        const u64 mask = 1ull << (slot % 64);
        return __atomic_fetch_and(&bits_[slot / 64], ~mask, __ATOMIC_RELEASE) & mask;
    }

    // A stable snapshot requires the caller to exclude producers. The
    // cancellation walk may clear the current bit during its callback.
    template <class F> void each(F visit) const {
        unsigned base = 0;
        for (const auto &word : bits_) {
            auto bits = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
            for (; bits; bits &= bits - 1)
                visit(base + unsigned(__builtin_ctzll(bits)));
            base += 64;
        }
    }

    bool pending() const {
        for (const auto &word : bits_)
            if (__atomic_load_n(&word, __ATOMIC_ACQUIRE))
                return true;
        return false;
    }

    unsigned count_hint() const {
        unsigned count = 0;
        for (const auto &word : bits_)
            count += __builtin_popcountll(__atomic_load_n(&word, __ATOMIC_RELAXED));
        return count;
    }

    template <class F> void drain(F take) {
        unsigned base = 0;
        for (auto &word : bits_) {
            if (__atomic_load_n(&word, __ATOMIC_SEQ_CST)) {
                auto bits = __atomic_exchange_n(&word, 0, __ATOMIC_SEQ_CST);
                for (; bits; bits &= bits - 1)
                    take(base + unsigned(__builtin_ctzll(bits)));
            }
            base += 64;
        }
    }
};

// Only the owning CPU edits its runnable FIFO. A thread uses the same
// links in a wait queue, a pending post and the FIFO, in that order.
template <class T> class LocalQueue {
    template <class> friend class Inbox;
    List<T> list_;
    u32 size_{};

    void append(T *first, T *last, unsigned count) {
        first->links.previous = list_.last;
        (list_.last ? list_.last->links.next : list_.first) = first;
        list_.last = last;
        size_ += count;
    }

  public:
    LocalQueue() = default;
    LocalQueue(const LocalQueue &) = delete;
    LocalQueue &operator=(const LocalQueue &) = delete;

    unsigned count() const { return size_; }

    T *first() const { return list_.first; }

    bool contains(const T &item) const { return list_.contains(item); }

    bool push(T &item) {
        if (contains(item))
            return false;
        list_.push(item);
        ++size_;
        return true;
    }

    bool erase(T &item) {
        if (!contains(item))
            return false;
        list_.erase(item);
        --size_;
        return true;
    }

    T *take() {
        auto *item = list_.first;
        if (item) {
            list_.erase(*item);
            --size_;
        }
        return item;
    }
};

// A post transfers a unique assignment. No producer dereferences the
// observed head. If an address is recycled before CAS, a successful CAS
// links the new occupant at the current head. Only the receiving CPU
// follows these links, after detaching the whole batch. Seq_cst pairs
// publication and the final rescan with the parking protocol.
template <class T> class alignas(64) Inbox {
    static_assert(__atomic_always_lock_free(sizeof(T *), nullptr));
    T *head_{};
    u32 count_{};

  public:
    Inbox() = default;
    Inbox(const Inbox &) = delete;
    Inbox &operator=(const Inbox &) = delete;

    bool post(T &item) {
        if (item.links.previous || item.links.next)
            return false;
        item.links.next = &item; // Mark even the first post as linked.
        __atomic_fetch_add(&count_, 1, __ATOMIC_RELAXED);
        auto *head = __atomic_load_n(&head_, __ATOMIC_RELAXED);
        do {
            item.links.previous = head;
        } while (!__atomic_compare_exchange_n(&head_, &head, &item, true, __ATOMIC_SEQ_CST,
                                              __ATOMIC_RELAXED));
        return true;
    }

    bool pending() const { return __atomic_load_n(&head_, __ATOMIC_SEQ_CST); }

    unsigned count_hint() const { return __atomic_load_n(&count_, __ATOMIC_RELAXED); }

    unsigned drain(LocalQueue<T> &queue) {
        if (!pending())
            return 0;
        auto *last = __atomic_exchange_n(&head_, nullptr, __ATOMIC_SEQ_CST);
        // Only this CPU can remove the observed head. Restore FIFO order
        // in one pass by completing the forward links from newest to oldest.
        auto *first = last;
        first->links.next = nullptr;
        unsigned count = 1;
        while (auto *previous = first->links.previous) {
            previous->links.next = first;
            first = previous;
            ++count;
        }
        queue.append(first, last, count);
        __atomic_fetch_sub(&count_, count, __ATOMIC_RELAXED);
        return count;
    }
};

// An ordered control request may refer to a pending post, the runnable
// FIFO or the current thread. Only the scheduler writer touches links.
// Other paths can observe pending work without inspecting its contents.
template <class T, auto Hook> class alignas(64) Changes {
    List<T, Hook> list_;
    bool pending_{};

  public:
    Changes() = default;
    Changes(const Changes &) = delete;
    Changes &operator=(const Changes &) = delete;

    bool pending() const { return __atomic_load_n(&pending_, __ATOMIC_ACQUIRE); }

    bool post(T &item) {
        if (list_.contains(item))
            return false;
        list_.push(item);
        __atomic_store_n(&pending_, true, __ATOMIC_RELEASE);
        return true;
    }

    bool erase(T &item) {
        if (!list_.first || !list_.contains(item))
            return false;
        list_.erase(item);
        if (!list_.first)
            __atomic_store_n(&pending_, false, __ATOMIC_RELEASE);
        return true;
    }

    T *take() {
        auto *item = list_.first;
        if (item)
            erase(*item);
        return item;
    }
};

// Only the owner writes this count. Rotation and local replacement
// preserve it. Load hints can include a racing post on either side
// of admission, both or neither, so widen the sum before placement.
class alignas(64) Pressure {
    u32 owned_{};

    u32 owned() const { return __atomic_load_n(&owned_, __ATOMIC_RELAXED); }

  public:
    [[nodiscard]] bool arrive(unsigned count = 1) {
        const auto before = owned();
        if (count > ~u32{} - before)
            return false;
        __atomic_store_n(&owned_, before + count, __ATOMIC_RELAXED);
        return true;
    }

    [[nodiscard]] bool depart() {
        const auto before = owned();
        if (!before)
            return false;
        __atomic_store_n(&owned_, before - 1, __ATOMIC_RELAXED);
        return true;
    }

    template <class T> u64 hint(const Inbox<T> &posted) const {
        return u64(owned()) + posted.count_hint();
    }
};
} // namespace kernel::index
