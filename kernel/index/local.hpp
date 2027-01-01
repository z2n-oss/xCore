#pragma once
#include "list.hpp"
#include "../sync.hpp"
#include <xc/base.hpp>

namespace kernel::index {
using namespace xc;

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

// The target CPU owns assignment changes. A producer holding the process
// gate can post while the target drains another process. The leaf lock
// protects links only. A popped item stays pinned by its CPU assignment.
template <class T, auto Hook> class alignas(64) Changes {
    BlockingLock lock_{contention::Group::control};
    List<T, Hook> list_;
    u32 count_{};

    void unlink(T &item) {
        list_.erase(item);
        __atomic_store_n(&count_, count() - 1, __ATOMIC_RELEASE);
    }

  public:
    Changes() = default;
    Changes(const Changes &) = delete;
    Changes &operator=(const Changes &) = delete;

    u32 count() const { return __atomic_load_n(&count_, __ATOMIC_ACQUIRE); }

    bool pending() const { return count() != 0; }

    bool post(T &item) {
        BlockingGuard guard(lock_);
        if (list_.contains(item))
            return false;
        list_.push(item);
        __atomic_store_n(&count_, count() + 1, __ATOMIC_RELEASE);
        return true;
    }

    // The process gate excludes a new post for this assignment.
    bool erase(T &item) {
        if (!pending())
            return false;
        BlockingGuard guard(lock_);
        if (!list_.contains(item))
            return false;
        unlink(item);
        return true;
    }

    T *take() {
        BlockingGuard guard(lock_);
        auto *item = list_.first;
        if (item)
            unlink(*item);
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
