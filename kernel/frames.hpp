#pragma once
#include "sync.hpp"
#include <xc/boot.hpp>
#include <xc/ownership.hpp>
#include <new>

namespace kernel::vm {
using namespace xc;

template <class T = u8> T *direct(u64 pa) {
    return reinterpret_cast<T *>(boot::direct_base + pa);
}

void initialize(const boot::Info &info);
u64 kernel_root();
u64 allocate();
u64 duplicate(u64 source);
void retain(u64 pa);
bool unique(u64 pa);
void release(u64 pa);
using OwnedFrame = UniqueResource<u64, release>;
usize free_count();
bool under_pressure();
void synchronize(u64 root);

// Typed pools use one physical frame per slab. Only non-full slabs are on
// the list. Returning the last slot immediately returns its frame as well.
template <class T> class Pool {
    union Slot {
        T value;
        Slot *next;

        Slot() : next{} {}

        ~Slot() {}
    };

  public:
    static constexpr usize capacity = (page_size - 4 * sizeof(usize)) / sizeof(Slot);

  private:
    struct Slab {
        Slab *next, *previous;
        Slot *free;
        usize used;
        Slot slots[capacity];
    };

    static_assert(sizeof(Slab) <= page_size && alignof(Slot) <= sizeof(usize));
    static inline Slab *first_{};
    alignas(64) static inline TicketLock lock_;

    static void insert(Slab *slab) {
        slab->next = first_;
        slab->previous = nullptr;
        if (first_)
            first_->previous = slab;
        first_ = slab;
    }

    static void unlink(Slab *slab) {
        if (slab->previous)
            slab->previous->next = slab->next;
        else
            first_ = slab->next;
        if (slab->next)
            slab->next->previous = slab->previous;
    }

  public:
    static void put(T *value) {
        value->~T();
        Guard guard(lock_);
        auto *slot = reinterpret_cast<Slot *>(value);
        const auto va = align_down(reinterpret_cast<u64>(slot));
        auto *slab = reinterpret_cast<Slab *>(va);
        if (!slab->free)
            insert(slab);
        slot->next = slab->free;
        slab->free = slot;
        if (!--slab->used) {
            unlink(slab);
            guard.reset();
            slab->~Slab();
            release(va - boot::direct_base);
        }
    }

    using Item = UniqueResource<T *, put>;

    [[nodiscard]] static Item take() {
        Guard guard(lock_);
        if (!first_) {
            auto pa = allocate();
            if (!pa)
                return {};
            auto *slab = ::new (direct(pa)) Slab{};
            for (auto &slot : slab->slots) {
                slot.next = slab->free;
                slab->free = &slot;
            }
            insert(slab);
        }
        Slab *slab = first_;
        auto *slot = slab->free;
        slab->free = slot->next;
        if (!slab->free)
            unlink(slab);
        ++slab->used;
        guard.reset();
        return Item{::new (&slot->value) T{}};
    }
};
} // namespace kernel::vm
