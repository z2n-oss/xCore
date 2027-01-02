#pragma once
#include "frames.hpp"
#include "arch/per_cpu.hpp"
#include "arch/x86_64/platform.hpp"
#include "sync.hpp"
#include <new>
#include <type_traits>

namespace kernel::vm {
enum class PoolMode { per_cpu, private_space };

// A private arena relies on its owner's lock and must outlive all slots.
// A shared arena has a cache line of its own. It locks links and occupancy
// only. Payload construction, destruction and frame returns run outside.
template <PoolMode Mode>
class alignas(Mode == PoolMode::private_space ? alignof(usize) : 64) SlabArena {
    template <class, PoolMode, class> friend class Pool;

    static constexpr bool private_space = Mode == PoolMode::private_space;

    struct FreeSlot {
        FreeSlot *next;
    };

    struct Layout {
        unsigned stride, capacity;
    };

    struct Page;

    struct Header {
        Page *next{}, *previous{};
        FreeSlot *free{};
        unsigned used{};
        SlabArena *owner{};
    };

    struct Page {
        Header head;
        alignas(FreeSlot) u8 bytes[page_size - sizeof(Header)];

        // Returned slots precede the first untouched one. With the list
        // exhausted, used counts the issued suffix. Link one more slot.
        void extend(Layout layout) {
            const auto offset = (layout.capacity - head.used - 1) * layout.stride;
            head.free = ::new (bytes + offset) FreeSlot{};
        }
    };

    static_assert(sizeof(Page) == page_size);

    struct Unlocked {
        constexpr explicit Unlocked(contention::Group) {}
    };

    [[no_unique_address]] std::conditional_t<private_space, Unlocked, BlockingLock> lock_{
        contention::Group::pool};
    Page *first_{};

    BlockingGuard acquire() {
        if constexpr (private_space)
            return {};
        else
            return BlockingGuard{lock_};
    }

    void insert(Page *page) {
        page->head.next = first_;
        page->head.previous = nullptr;
        if (first_)
            first_->head.previous = page;
        first_ = page;
    }

    void unlink(Page *page) {
        auto &head = page->head;
        if (head.previous)
            head.previous->head.next = head.next;
        else
            first_ = head.next;
        if (head.next)
            head.next->head.previous = head.previous;
    }

    static Page *page_of(void *slot) {
        return reinterpret_cast<Page *>(align_down(reinterpret_cast<usize>(slot)));
    }

    static consteval Layout layout(usize bytes) {
        const auto stride = align_up(max(bytes, sizeof(FreeSlot)), alignof(FreeSlot));
        return {unsigned(stride), unsigned(sizeof(Page::bytes) / stride)};
    }

    static u64 frame(void *slot) {
        return reinterpret_cast<u64>(page_of(slot)) - boot::direct_base;
    }

    // A live slot pins the page and the owner is immutable.
    static SlabArena &owner(void *slot) { return *page_of(slot)->head.owner; }

    [[nodiscard]] void *take(Layout layout, Page *fresh = nullptr) {
        auto guard = acquire();
        if (!first_) {
            if (!fresh)
                return nullptr;
            first_ = fresh;
        }
        auto *page = first_;
        auto &head = page->head;
        auto *slot = head.free;
        head.free = slot->next;
        ++head.used;
        if (!head.free) {
            if (head.used == layout.capacity)
                unlink(page);
            else
                page->extend(layout);
        }
        return slot;
    }

    // True transfers the now-empty frame back to the caller.
    [[nodiscard]] static bool put(void *slot) {
        auto *page = page_of(slot);
        auto &head = page->head;
        auto &home = *head.owner;
        auto guard = home.acquire();
        if (!head.free)
            home.insert(page);
        head.free = ::new (slot) FreeSlot{head.free};
        if (!--head.used) {
            home.unlink(page);
            return true;
        }
        return false;
    }

    // Growth depends on the frame source and ownership protocol. Pass in
    // the caller's arena set so payload types share this cold path.
    template <class Source>
    [[gnu::noinline]] void *grow(Layout layout, arch::PerCpu<SlabArena> *peers) {
        UniqueResource<u64, Source::release> page{Source::allocate()};
        if (!page) {
            // Never hold two arena locks while borrowing under pressure.
            if constexpr (!private_space)
                for (auto &arena : *peers)
                    if (auto *slot = arena.take(layout))
                        return slot;
            return nullptr;
        }
        // A remote return may have replenished the arena during growth.
        auto *fresh = ::new (direct(page.get())) Page;
        fresh->head.owner = this;
        fresh->extend(layout);
        auto *slot = take(layout, fresh);
        if (page_of(slot) == fresh)
            (void)page.release();
        return slot;
    }
};

// Each payload type owns its arenas. Only the shape and lifetime of a slot
// depend on T. The frame source always receives its own pages back.
template <class T, PoolMode Mode = PoolMode::per_cpu, class Source = DataFrames> class Pool {
    static constexpr bool private_space = Mode == PoolMode::private_space;
    using Arena = SlabArena<Mode>;
    static constexpr auto layout = Arena::layout(sizeof(T));
    static_assert(layout.capacity && alignof(T) <= alignof(usize));

    static inline constinit arch::PerCpu<Arena> arenas_;

  public:
    static constexpr usize capacity = layout.capacity;

    static void initialize(unsigned count)
        requires(!private_space)
    {
        arenas_.initialize(count);
    }

    static unsigned owner(T *value)
        requires(!private_space)
    {
        return unsigned(&Arena::owner(value) - arenas_.begin());
    }

    static void put(T *value) {
        value->~T();
        if (Arena::put(value))
            Source::release(Arena::frame(value));
    }

    using Item = UniqueResource<T *, put>;

  private:
    static Item take_from(Arena &home) {
        auto *slot = home.take(layout);
        if (!slot)
            slot = home.template grow<Source>(layout, private_space ? nullptr : &arenas_);
        return slot ? Item{::new (slot) T{}} : Item{};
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
