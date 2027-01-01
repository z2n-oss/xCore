#pragma once
#include "boot.hpp"
#include "sync.hpp"
#include "arch/per_cpu.hpp"
#include "arch/x86_64/platform.hpp"
#include <xc/boot/protocol.hpp>
#include <xc/ownership.hpp>
#include <new>
#include <type_traits>

namespace kernel::vm {
using namespace xc;

template <class T = u8> T *direct(u64 pa) {
    return reinterpret_cast<T *>(boot::direct_base + pa);
}

// A retain must borrow an existing reference and synchronize with its
// owner. The caller of drop owns one reference exclusively. If an acquire
// sees one, all other owners have surrendered their rights to retain it.
// Only publication into the free map can make the frame reachable again.
class FrameReferences {
    u64 count_;

  public:
    void open() { __atomic_store_n(&count_, 1, __ATOMIC_RELAXED); }

    void retain() {
        const auto before = __atomic_fetch_add(&count_, 1, __ATOMIC_RELAXED);
        if (!before || before == ~u64{})
            panic("frame reference overflow");
    }

    bool unique() const { return __atomic_load_n(&count_, __ATOMIC_ACQUIRE) == 1; }

    [[nodiscard]] bool drop() {
        if (unique()) {
            __atomic_store_n(&count_, 0, __ATOMIC_RELAXED);
            return true;
        }
        const auto before = __atomic_fetch_sub(&count_, 1, __ATOMIC_ACQ_REL);
        if (!before)
            panic("frame reference underflow");
        return before == 1;
    }
};

static_assert(sizeof(FrameReferences) == sizeof(u64) &&
              std::is_trivially_copyable_v<FrameReferences> &&
              std::is_trivially_default_constructible_v<FrameReferences>);

void initialize(const boot::Info &info);
void initialize_frame_arenas(unsigned count);
u64 kernel_root();
u64 allocate();
u64 duplicate(u64 source);
void retain(u64 pa);
bool unique(u64 pa);
void release(u64 pa);
using OwnedFrame = UniqueResource<u64, release>;

// The caller owns each reference up to add(). A full batch can return
// pages immediately, so a translation retirement must first prove that
// no target CPU can still use them.
class [[nodiscard]] FrameBatch {
  public:
    static constexpr unsigned chunk = 64;
    static constexpr unsigned capacity = chunk + 6;

  private:
    u64 frames_[capacity];
    unsigned count_{};
    void flush();

  public:
    FrameBatch() = default;
    FrameBatch(const FrameBatch &) = delete;
    FrameBatch &operator=(const FrameBatch &) = delete;

    ~FrameBatch() {
        if (count_)
            flush();
    }

    // The last six slots let a short unmap retain detached ancestors
    // without flushing before its remote acknowledgments arrive.
    [[nodiscard]] bool try_defer(u64 pa) {
        if (count_ == capacity)
            return false;
        frames_[count_++] = pa;
        return true;
    }

    // Resume ordinary streaming after the deferred buffer fills. Return
    // a whole allocator word and carry the detached tail only once.
    void spill() {
        if (count_ != capacity)
            panic("partial retirement spill");
        count_ = chunk;
        flush();
        for (unsigned i = chunk; i < capacity; ++i)
            frames_[count_++] = frames_[i];
    }

    void add(u64 pa) {
        if (count_ >= chunk)
            flush();
        frames_[count_++] = pa;
    }
};

usize free_count();
bool under_pressure();

// Each CPU allocates from its own list of non-full slabs. A remote free
// returns to the slab's owner. Locks protect only links and occupancy.
// The last return immediately releases the slab's physical frame.
// A private pool can instead reuse its owner's lock. Its owner must
// outlive all slots. Each pool returns pages to its own frame source.
enum class PoolMode { per_cpu, private_space };

template <class T, PoolMode Mode = PoolMode::per_cpu, u64 (*Acquire)() = allocate,
          void (*Return)(u64) = release>
class Pool {
    static constexpr bool private_space = Mode == PoolMode::private_space;

    union Slot {
        T value;
        Slot *next;

        Slot() : next{} {}

        ~Slot() {}
    };

    struct Arena;
    struct Slab;

    struct Header {
        Slab *next, *previous;
        Slot *free;
        unsigned used;
        Arena *owner;
    };

  public:
    static constexpr usize capacity = (page_size - sizeof(Header)) / sizeof(Slot);

  private:
    struct Slab : Header {
        Slot slots[capacity];
    };

    static_assert(capacity && sizeof(Slab) <= page_size && alignof(Slot) <= sizeof(usize));

    static void discard(Slab *slab) {
        const auto pa = reinterpret_cast<u64>(slab) - boot::direct_base;
        slab->~Slab();
        Return(pa);
    }

    using OwnedSlab = UniqueResource<Slab *, discard>;

    struct Unlocked {
        constexpr explicit Unlocked(contention::Group) {}
    };

    struct alignas(private_space ? alignof(usize) : 64) Arena {
        [[no_unique_address]] std::conditional_t<private_space, Unlocked, BlockingLock> lock{
            contention::Group::pool};

        BlockingGuard acquire() {
            if constexpr (private_space)
                return BlockingGuard{};
            else
                return BlockingGuard{lock};
        }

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
            auto guard = acquire();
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
            auto guard = acquire();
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

    static inline constinit arch::PerCpu<Arena> arenas_;

    static Slab *slab_of(T *value) {
        return reinterpret_cast<Slab *>(align_down(reinterpret_cast<u64>(value)));
    }

    [[gnu::noinline]] static Slot *grow(Arena &home) {
        const auto pa = Acquire();
        if (!pa) {
            // Allocation under pressure can borrow an existing slot. Each
            // probe releases its lock before trying the next arena.
            if constexpr (!private_space)
                for (auto &arena : arenas_)
                    if (auto *slot = arena.take())
                        return slot;
            return nullptr;
        }
        OwnedSlab slab{::new (direct(pa)) Slab{}};
        slab->owner = &home;
        for (auto &slot : slab->slots) {
            slot.next = slab->free;
            slab->free = &slot;
        }
        // A remote free may have replenished this arena in the meantime.
        return home.take(&slab);
    }

  public:
    static void initialize(unsigned count)
        requires(!private_space)
    {
        arenas_.initialize(count);
    }

    // A live slot pins its slab and the owner is immutable, even if a
    // remote CPU borrowed the slot under memory pressure.
    static unsigned owner(T *value)
        requires(!private_space)
    {
        return unsigned(slab_of(value)->owner - arenas_.begin());
    }

    static void put(T *value) {
        value->~T();
        auto *slot = reinterpret_cast<Slot *>(value);
        auto *slab = slab_of(value);
        slab->owner->put(slab, slot);
    }

    using Item = UniqueResource<T *, put>;

  private:
    static Item take_from(Arena &home) {
        auto *slot = home.take();
        if (!slot)
            slot = grow(home);
        return slot ? Item{::new (&slot->value) T{}} : Item{};
    }

  public:
    [[nodiscard]] static Item take()
        requires(!private_space)
    {
        return take_from(arenas_[arch::cpu()]);
    }

    class LocalPool {
        Arena home_;

      public:
        LocalPool() = default;
        LocalPool(const LocalPool &) = delete;
        LocalPool &operator=(const LocalPool &) = delete;

        [[nodiscard]] Item take()
            requires private_space
        {
            return take_from(home_);
        }
    };
};
} // namespace kernel::vm
