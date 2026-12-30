#pragma once
#include "sync.hpp"
#include "arch/x86_64/platform.hpp"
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

// Each CPU allocates from its own list of non-full slabs. A remote free
// returns to the slab's owner. Locks protect only links and occupancy.
// The last return immediately releases the slab's physical frame.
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
        unsigned used, owner;
        Slot slots[capacity];
    };

    static_assert(sizeof(Slab) <= page_size && alignof(Slot) <= sizeof(usize));

    static void discard(Slab *slab) {
        const auto pa = reinterpret_cast<u64>(slab) - boot::direct_base;
        slab->~Slab();
        release(pa);
    }

    using OwnedSlab = UniqueResource<Slab *, discard>;

    struct alignas(64) Arena {
        TicketLock lock{contention::Group::pool};
        Slab *first{};

        void insert(Slab *slab) {
            slab->next = first;
            slab->previous = nullptr;
            if (first)
                first->previous = slab;
            first = slab;
        }

        void unlink(Slab *slab) {
            if (slab->previous)
                slab->previous->next = slab->next;
            else
                first = slab->next;
            if (slab->next)
                slab->next->previous = slab->previous;
        }

        Slot *take(OwnedSlab *fresh = nullptr) {
            Guard guard(lock);
            if (!first) {
                if (!fresh)
                    return nullptr;
                insert(fresh->release());
            }
            auto *slab = first;
            auto *slot = slab->free;
            slab->free = slot->next;
            if (!slab->free)
                unlink(slab);
            ++slab->used;
            return slot;
        }

        void put(Slab *slab, Slot *slot) {
            Guard guard(lock);
            if (!slab->free)
                insert(slab);
            slot->next = slab->free;
            slab->free = slot;
            if (!--slab->used) {
                unlink(slab);
                guard.reset();
                discard(slab);
            }
        }
    };

    static inline constinit Arena arenas_[arch::max_cpus]{};

    [[gnu::noinline]] static Slot *grow(unsigned owner) {
        const auto pa = allocate();
        if (!pa) {
            // Allocation under pressure can borrow an existing slot. Each
            // probe releases its lock before trying the next arena.
            for (unsigned i = 0; i < arch::max_cpus; ++i)
                if (auto *slot = arenas_[(owner + i) % arch::max_cpus].take())
                    return slot;
            return nullptr;
        }
        OwnedSlab slab{::new (direct(pa)) Slab{}};
        slab->owner = owner;
        for (auto &slot : slab->slots) {
            slot.next = slab->free;
            slab->free = &slot;
        }
        // A remote free may have replenished this arena in the meantime.
        return arenas_[owner].take(&slab);
    }

  public:
    static void put(T *value) {
        value->~T();
        auto *slot = reinterpret_cast<Slot *>(value);
        auto *slab = reinterpret_cast<Slab *>(align_down(reinterpret_cast<u64>(slot)));
        arenas_[slab->owner].put(slab, slot);
    }

    using Item = UniqueResource<T *, put>;

    [[nodiscard]] static Item take() {
        const auto owner = arch::cpu();
        auto *slot = arenas_[owner].take();
        if (!slot)
            slot = grow(owner);
        return slot ? Item{::new (&slot->value) T{}} : Item{};
    }
};
} // namespace kernel::vm
