#pragma once
#include "../sync.hpp"

namespace kernel::index {
// Each nonempty band belongs to one allocator shard. The availability
// word is local to that shard. A fully allocated band has no list links.
// Metadata has a stable address independent of the number of RAM ranges.
struct alignas(64) FrameBand {
    static constexpr unsigned width = 64;
    u64 available;
    FrameBand *next;
    u64 first;
};

// The backend maps a band number to permanent storage. Page zero is the
// allocation failure sentinel. Boot supplies only trusted nonzero PFNs.
template <class Storage, unsigned Shards> class FrameBands {
    static_assert(Shards && Shards <= 64);
    static constexpr unsigned width = FrameBand::width;

    struct alignas(64) Arena {
        BlockingLock lock{contention::Group::frames};
        FrameBand *first{};
        usize count{};

        usize size() const { return __atomic_load_n(&count, __ATOMIC_RELAXED); }

        void set_size(usize n) { __atomic_store_n(&count, n, __ATOMIC_RELAXED); }

        // The owner holds the arena or is initializing it before SMP.
        void push(u64 index, u64 returned) {
            auto &band = Storage::band(index);
            if (band.available & returned)
                panic("double frame release");
            if (!band.available) {
                band.first = index * width;
                band.next = first;
                first = &band;
            }
            band.available |= returned;
        }

        u64 pop() {
            auto &band = *first;
            const auto page = band.first + __builtin_ctzll(band.available);
            band.available &= band.available - 1;
            if (!band.available)
                first = band.next;
            return page;
        }
    };

    Arena arenas_[Shards]{};

    static constexpr unsigned owner(u64 page) { return page / width % Shards; }

    static void push(Arena &arena, u64 page) { arena.push(page / width, u64{1} << (page % width)); }

    // A batch contains up to one word of positions. Record only owners
    // present in this batch, then take each corresponding lock once.
    [[gnu::noinline]] void mixed(const u64 *frames, unsigned count) {
        while (count) {
            const auto chunk = count > 64 ? 64 : count;
            u64 pending[Shards]{};
            u64 owners = 0;
            for (unsigned i = 0; i < chunk; ++i) {
                const auto home = owner(frames[i]);
                owners |= u64{1} << home;
                pending[home] |= u64{1} << i;
            }
            while (owners) {
                const auto home = __builtin_ctzll(owners);
                owners &= owners - 1;
                auto &arena = arenas_[home];
                auto mask = pending[home];
                BlockingGuard guard(arena.lock);
                const auto amount = __builtin_popcountll(mask);
                do {
                    push(arena, frames[__builtin_ctzll(mask)]);
                    mask &= mask - 1;
                } while (mask);
                arena.set_size(arena.size() + amount);
            }
            count -= chunk;
            frames += chunk;
        }
    }

  public:
    void seed(u64 first, u64 end) {
        while (first < end) {
            const auto bit = first % width;
            const auto n = min(width - bit, end - first);
            auto &arena = arenas_[owner(first)];
            arena.push(first / width, (~u64{} >> (width - n)) << bit);
            arena.set_size(arena.size() + n);
            first += n;
        }
    }

    void give(u64 page) {
        auto &arena = arenas_[owner(page)];
        BlockingGuard guard(arena.lock);
        push(arena, page);
        arena.set_size(arena.size() + 1);
    }

    void give_many(const u64 *frames, unsigned count) {
        if (!count)
            return;
        const auto home = owner(frames[0]);
        for (unsigned i = 1; i < count; ++i)
            if (owner(frames[i]) != home)
                return mixed(frames, count);
        auto &arena = arenas_[home];
        BlockingGuard guard(arena.lock);
        for (unsigned i = 0; i < count; ++i)
            push(arena, frames[i]);
        arena.set_size(arena.size() + count);
    }

    [[nodiscard]] u64 take(unsigned preferred) {
        auto index = preferred % Shards;
        for (unsigned n = 0; n < Shards; ++n) {
            auto &arena = arenas_[index];
            if (arena.size()) {
                BlockingGuard guard(arena.lock);
                if (arena.first) {
                    arena.set_size(arena.size() - 1);
                    return arena.pop();
                }
            }
            if (++index == Shards)
                index = 0;
        }
        return 0;
    }

    bool under_pressure(unsigned preferred, usize reserve) const {
        return arenas_[preferred % Shards].size() <= reserve && size() <= reserve;
    }

    usize size() const {
        usize total = 0;
        for (const auto &arena : arenas_)
            total += arena.size();
        return total;
    }
};
} // namespace kernel::index
