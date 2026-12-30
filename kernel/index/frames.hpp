#pragma once
#include "../slots.hpp"
#include "../sync.hpp"

namespace kernel::index {
// Successive bands of physical frames rotate across arenas. A sparse
// firmware memory map can leave some arenas empty. No frame is reserved
// for a particular CPU, even before the secondary processors are online.
template <unsigned Frames, unsigned Arenas, unsigned Band> class FrameMap {
    static_assert(Arenas && Band && Frames % (Arenas * Band) == 0);
    static constexpr unsigned capacity = Frames / Arenas;

    struct alignas(64) Arena {
        BlockingLock lock{contention::Group::frames};
        unsigned count{};
        Slots<capacity, false> free;

        unsigned size() const { return __atomic_load_n(&count, __ATOMIC_RELAXED); }

        void set_size(unsigned n) { __atomic_store_n(&count, n, __ATOMIC_RELAXED); }
    };

    Arena arenas_[Arenas]{};

    static constexpr unsigned local_index(unsigned frame) {
        return frame / (Band * Arenas) * Band + frame % Band;
    }

    static bool direct(Arena &arena, const u64 *frames, unsigned count) {
        BlockingGuard guard(arena.lock);
        unsigned size = arena.size();
        for (unsigned i = 0; i < count; ++i) {
            if (!arena.free.give(local_index(unsigned(frames[i])))) {
                arena.set_size(size);
                return false;
            }
            ++size;
        }
        arena.set_size(size);
        return true;
    }

  public:
    [[nodiscard]] bool give(unsigned frame) {
        if (frame >= Frames)
            return false;
        auto &arena = arenas_[frame / Band % Arenas];
        const auto index = local_index(frame);
        BlockingGuard guard(arena.lock);
        if (!arena.free.give(index))
            return false;
        arena.set_size(arena.size() + 1);
        return true;
    }

    // Batches transferring final references have unique entries. Check
    // the common, single-owner case before building a dispatch bitmap.
    // An invalid or duplicate input is a fatal caller bug. An earlier
    // subset may already be available when we detect it.
    [[nodiscard]] bool give_many(const u64 *frames, unsigned count) {
        if (!count)
            return true;
        const auto owner = frames[0] / Band % Arenas;
        for (unsigned i = 0; i < count; ++i) {
            if (frames[i] >= Frames)
                return false;
            if (frames[i] / Band % Arenas != owner)
                return mixed(frames, count);
        }
        return direct(arenas_[owner], frames, count);
    }

  private:
    // Each bit denotes an input position. Publish up to 64 frames per
    // owner without ever nesting two arena guards.
    [[gnu::noinline]] bool mixed(const u64 *frames, unsigned count) {
        static_assert(Arenas <= 64);
        while (count) {
            const auto chunk = count > 64 ? 64 : count;
            u64 pending[Arenas]{};
            u64 owners = 0;
            for (unsigned i = 0; i < chunk; ++i) {
                if (frames[i] >= Frames)
                    return false;
                const auto home = unsigned(frames[i]) / Band % Arenas;
                owners |= u64{1} << home;
                pending[home] |= u64{1} << i;
            }
            while (owners) {
                const unsigned home = __builtin_ctzll(owners);
                owners &= owners - 1;
                auto &arena = arenas_[home];
                auto mask = pending[home];
                BlockingGuard guard(arena.lock);
                auto free = arena.size();
                do {
                    const auto frame = unsigned(frames[__builtin_ctzll(mask)]);
                    if (!arena.free.give(local_index(frame))) {
                        arena.set_size(free);
                        return false;
                    }
                    ++free;
                    mask &= mask - 1;
                } while (mask);
                arena.set_size(free);
            }
            count -= chunk;
            frames += chunk;
        }
        return true;
    }

  public:
    [[nodiscard]] unsigned take(unsigned preferred) {
        for (unsigned i = 0; i < Arenas; ++i) {
            const auto home = (preferred + i) % Arenas;
            auto &arena = arenas_[home];
            if (!arena.size())
                continue;
            BlockingGuard guard(arena.lock);
            const auto index = arena.free.take();
            if (index != capacity) {
                arena.set_size(arena.size() - 1);
                return (index / Band * Arenas + home) * Band + index % Band;
            }
        }
        return Frames;
    }

    // The reserve is a soft watermark. Avoid accessing another CPU's
    // counter whenever the local arena alone has enough space.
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
