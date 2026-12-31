#pragma once
#include <xc/base.hpp>

namespace holdout {
using namespace xc;

inline constexpr u32 capacity = 8, longest = 257;

struct Batch {
    u32 width, shared;
};

struct Counts {
    u32 completed{}, shared{};

    void add(Batch batch) {
        completed += batch.width;
        shared += __builtin_popcount(batch.shared);
    }

    bool operator==(const Counts &) const = default;
};

// This is a fixed input trace. Nothing here observes delivery times,
// queue state or the kernel being evaluated.
struct Trace {
    u32 profile, cpus;

    constexpr u32 turns() const { return profile == 1 ? 173 : profile == 2 ? 211 : longest; }

    constexpr u32 lanes() const {
        if (profile == 1)
            return max(2, (cpus + 1) / 2);
        return profile == 2 ? cpus - 1 : min(cpus + 1, capacity);
    }

    constexpr u32 client(u32 lane) const {
        if (profile == 1)
            return 1 + lane % (cpus - 1);
        return profile == 2 ? cpus - 1 - lane : (lane + 2) % cpus;
    }

    constexpr u32 server(u32 lane) const {
        if (profile == 1)
            return lane % 2 ? cpus - 1 : client(lane);
        return profile == 2 ? 1 + (lane + 1) % (cpus - 1) : (2 * lane + 1) % cpus;
    }

    constexpr bool shared(u32 lane, u32 turn, u32 slot) const {
        if (profile == 1)
            return (turn + 5 * lane) % 13 == 0;
        if (profile == 2) {
            static constexpr u32 limits[]{2, 5, 11};
            return (5 * slot + turn + lane) % 13 < limits[lane % 3];
        }
        const auto phase = turn % 37;
        if (phase < 19)
            return true;
        if (phase < 23)
            return (slot + lane) % 2 == 0;
        return lane % 3 == 0 && (slot + turn) % 5 != 0;
    }

    constexpr Batch batch(u32 lane, u32 turn) const {
        static constexpr u32 widths[]{11, 3, 15, 1, 9, 8, 6, 14, 16, 4, 12, 7, 2, 13, 5, 10};
        const auto offset = turn + 7 * lane + 3 * profile + 5 * (turn / 16);
        Batch result{widths[offset % 16], 0};
        for (u32 slot = 0; slot < result.width; ++slot)
            if (shared(lane, turn, slot))
                result.shared |= 1u << slot;
        return result;
    }

    Counts offered(u32 lane) const {
        Counts result;
        for (u32 turn = 0; turn < turns(); ++turn)
            result.add(batch(lane, turn));
        return result;
    }
};
} // namespace holdout
