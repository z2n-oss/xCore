#pragma once
#include <xc/base.hpp>
#include <memory>

namespace waits {
using namespace xc;

// Comparison only. A slot follows the head, which in turn points back
// to the slot. Only rehash and deletion can move a live slot.
constexpr u64 mix(u64 x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

template <class T> class Flat {
    struct Slot {
        u64 key;
        T *head;
    };

    Slot local_[4]{};
    std::unique_ptr<Slot[]> allocation_;
    Slot *slots_{local_};
    usize count_{}, mask_{3};

    usize position(u64 key) const {
        auto i = mix(key) & mask_;
        while (slots_[i].head && slots_[i].key != key)
            i = (i + 1) & mask_;
        return i;
    }

    static void set(Slot &slot, u64 key, T &head) {
        slot = {key, &head};
        head.word_hook.slot = &slot;
    }

    void grow() {
        const auto old = mask_ + 1;
        auto fresh = std::make_unique<Slot[]>(2 * old);
        auto *range = slots_;
        mask_ = 2 * old - 1;
        slots_ = fresh.get();
        for (usize i = 0; i < old; ++i)
            if (auto [key, head] = range[i]; head)
                set(slots_[position(key)], key, *head);
        allocation_ = std::move(fresh);
    }

  public:
    struct Hook {
        Slot *slot{};

        bool linked() const { return slot; }
    };

    bool pending() const { return count_; }

    T *find(u64 key) const { return slots_[position(key)].head; }

    T *insert(u64 key, T &item) {
        auto i = position(key);
        if (slots_[i].head)
            return slots_[i].head;
        if (4 * count_ == 3 * (mask_ + 1)) {
            grow();
            i = position(key);
        }
        set(slots_[i], key, item);
        ++count_;
        return &item;
    }

    void replace(T &old, T &next) {
        auto &slot = *old.word_hook.slot;
        set(slot, slot.key, next);
        old.word_hook.slot = nullptr;
    }

    void erase(T &item) {
        auto hole = usize(item.word_hook.slot - slots_);
        item.word_hook.slot = nullptr;
        if (!--count_ && allocation_) {
            allocation_.reset();
            for (auto &slot : local_)
                slot.head = nullptr;
            mask_ = 3;
            slots_ = local_;
            return;
        }
        // Move only entries whose search interval crosses this hole.
        for (auto i = (hole + 1) & mask_; slots_[i].head; i = (i + 1) & mask_) {
            auto [key, head] = slots_[i];
            const auto home = mix(key) & mask_;
            if (((hole - home) & mask_) < ((i - home) & mask_)) {
                set(slots_[hole], key, *head);
                hole = i;
            }
        }
        slots_[hole].head = nullptr;
    }
};
} // namespace waits
