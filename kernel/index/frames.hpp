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

  public:
    [[nodiscard]] bool give(unsigned frame) {
        if (frame >= Frames)
            return false;
        auto &arena = arenas_[frame / Band % Arenas];
        const auto index = frame / (Band * Arenas) * Band + frame % Band;
        BlockingGuard guard(arena.lock);
        if (!arena.free.give(index))
            return false;
        arena.set_size(arena.size() + 1);
        return true;
    }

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
