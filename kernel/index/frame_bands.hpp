#pragma once
#include "../sync.hpp"
#include "../arch/per_cpu.hpp"

namespace kernel::index {
// Each nonempty band belongs to one allocator shard. The availability
// word is local to that shard. A fully allocated band has no list links.
// Metadata has a stable address independent of the number of RAM ranges.
struct alignas(64) FrameBand {
    static constexpr unsigned width = 64;
    u64 available;
    FrameBand *next;
    u64 first;
    unsigned owner;
};

// The backend maps a band number to permanent storage. Page zero is the
// allocation failure sentinel. Boot supplies only trusted nonzero PFNs.
template <class Storage> class FrameBands {
    static constexpr unsigned width = FrameBand::width;

    struct alignas(64) Arena {
        BlockingLock lock{contention::Group::frames};
        FrameBand *first{};
        usize count{};

        usize size() const { return __atomic_load_n(&count, __ATOMIC_RELAXED); }

        void set_size(usize n) { __atomic_store_n(&count, n, __ATOMIC_RELAXED); }

        // The owner holds the arena or is initializing it before SMP.
        void push(FrameBand &band, u64 returned) {
            if (band.available & returned)
                panic("double frame release");
            if (!band.available) {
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

    arch::PerCpu<Arena> arenas_;

    static unsigned owner(u64 page) { return Storage::band(page / width).owner; }

    static void push(Arena &arena, u64 page) {
        arena.push(Storage::band(page / width), u64{1} << (page % width));
    }

    // Positions in a batch fit in one word. Process only the CPU words
    // represented in the batch, taking each affected lock once. Temporary
    // storage stays bounded even as the number of CPU arenas grows.
    [[gnu::noinline]] void mixed(const u64 *frames, unsigned count) {
        while (count) {
            const auto chunk = min(count, width);
            u64 remaining = ~u64{} >> (width - chunk);
            while (remaining) {
                const auto base = owner(frames[__builtin_ctzll(remaining)]) / width * width;
                u64 pending[width], owners = 0;
                for (auto scan = remaining; scan; scan &= scan - 1) {
                    const auto index = __builtin_ctzll(scan);
                    const auto lane = owner(frames[index]) - base;
                    if (lane >= width)
                        continue;
                    const auto flag = u64{1} << lane;
                    const auto bit = u64{1} << index;
                    pending[lane] = (owners & flag ? pending[lane] : 0) | bit;
                    owners |= flag;
                    remaining &= ~bit;
                }
                for (; owners; owners &= owners - 1) {
                    const auto lane = __builtin_ctzll(owners);
                    auto &arena = arenas_[base + lane];
                    auto mask = pending[lane];
                    BlockingGuard guard(arena.lock);
                    const auto amount = __builtin_popcountll(mask);
                    do {
                        push(arena, frames[__builtin_ctzll(mask)]);
                        mask &= mask - 1;
                    } while (mask);
                    arena.set_size(arena.size() + amount);
                }
            }
            count -= chunk;
            frames += chunk;
        }
    }

  public:
    void initialize(unsigned count) { arenas_.initialize(count); }

    void seed(u64 first, u64 end) {
        auto home = unsigned(first / width % arenas_.size());
        while (first < end) {
            const auto bit = first % width;
            const auto n = min(width - bit, end - first);
            auto &band = Storage::band(first / width);
            // The CPU owner and first PFN remain immutable, including
            // when all pages are in use and the band is off its list.
            band.first = first - bit;
            band.owner = home;
            auto &arena = arenas_[home];
            arena.push(band, (~u64{} >> (width - n)) << bit);
            arena.set_size(arena.size() + n);
            if (++home == arenas_.size())
                home = 0;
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
        auto index = preferred;
        for (unsigned n = 0; n < arenas_.size(); ++n) {
            auto &arena = arenas_[index];
            if (arena.size()) {
                BlockingGuard guard(arena.lock);
                if (arena.first) {
                    arena.set_size(arena.size() - 1);
                    return arena.pop();
                }
            }
            if (++index == arenas_.size())
                index = 0;
        }
        return 0;
    }

    bool under_pressure(unsigned preferred, usize reserve) const {
        return arenas_[preferred].size() <= reserve && size() <= reserve;
    }

    usize size() const {
        usize total = 0;
        for (const auto &arena : arenas_)
            total += arena.size();
        return total;
    }
};
} // namespace kernel::index
