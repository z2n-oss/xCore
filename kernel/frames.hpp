#pragma once
#include <xc/boot.hpp>

namespace kernel::vm {
using namespace xc;

template <class T = u8> T *direct(u64 pa) {
    return reinterpret_cast<T *>(boot::direct_base + pa);
}

void initialize(const boot::Info &info);
u64 kernel_root();
u64 allocate();
void retain(u64 pa);
bool unique(u64 pa);
void release(u64 pa);
usize free_count();
bool under_pressure();
void synchronize(u64 root);

// Typed pools use one physical frame per slab. Only non-full slabs are on
// the list. Returning the last slot immediately returns its frame as well.
template <class T> class Pool {
    union Slot {
        T value;
        Slot *next;
    };

    struct Slab {
        Slab *next, *previous;
        Slot *free;
        usize used;
        Slot slots[(page_size - 4 * sizeof(usize)) / sizeof(Slot)];
    };

    static_assert(sizeof(Slab) <= page_size && alignof(Slot) <= sizeof(usize));
    Slab *first_{};

    void insert(Slab *slab) {
        slab->next = first_;
        slab->previous = nullptr;
        if (first_)
            first_->previous = slab;
        first_ = slab;
    }

    void unlink(Slab *slab) {
        if (slab->previous)
            slab->previous->next = slab->next;
        else
            first_ = slab->next;
        if (slab->next)
            slab->next->previous = slab->previous;
    }

  public:
    T *take() {
        if (!first_) {
            auto pa = allocate();
            if (!pa)
                return nullptr;
            auto *slab = direct<Slab>(pa);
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
        slot->value = {};
        return &slot->value;
    }

    void put(T *value) {
        auto *slot = reinterpret_cast<Slot *>(value);
        const auto va = align_down(reinterpret_cast<u64>(slot));
        auto *slab = reinterpret_cast<Slab *>(va);
        if (!slab->free)
            insert(slab);
        slot->next = slab->free;
        slab->free = slot;
        if (!--slab->used) {
            unlink(slab);
            release(va - boot::direct_base);
        }
    }
};
} // namespace kernel::vm
