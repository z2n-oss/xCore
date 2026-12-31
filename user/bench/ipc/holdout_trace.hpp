#pragma once
#include <xc/base.hpp>

namespace holdout {
using namespace xc;

inline constexpr u32 longest = 257;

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

    constexpr u32 turns() const {
        if (profile >= 4)
            return (profile + 2) * 32;
        return profile == 1 ? 173 : profile == 2 ? 211 : longest;
    }

    constexpr u32 lanes() const {
        if (profile >= 4)
            return profile == 4 ? (3 * cpus + 3) / 4 : profile == 5 ? cpus / 2 + 1 : cpus;
        if (profile == 1)
            return max(2, (cpus + 1) / 2);
        // Profile C freezes its offered load at eight lanes. Other
        // profiles keep growing with the machine.
        return profile == 2 ? cpus - 1 : min(cpus + 1, 8);
    }

    constexpr u32 client(u32 lane) const {
        if (profile == 1 || profile == 4)
            return 1 + lane % (cpus - 1);
        if (profile >= 5)
            return profile == 5 ? lane : (lane + 1) % cpus;
        return profile == 2 ? cpus - 1 - lane : (lane + 2) % cpus;
    }

    constexpr u32 server(u32 lane) const {
        if (profile == 4)
            return (client(lane) + cpus / 2) % cpus;
        if (profile == 5)
            return lane % 2 ? cpus - 1 - lane : lane;
        if (profile == 6)
            return (lane + cpus - 1) % cpus;
        if (profile == 1)
            return lane % 2 ? cpus - 1 : client(lane);
        return profile == 2 ? 1 + (lane + 1) % (cpus - 1) : (2 * lane + 1) % cpus;
    }

    constexpr bool shared(u32 lane, u32 turn, u32 slot, u32 width) const {
        if (profile == 4)
            return (turn / 8 + lane) % 4 == 0;
        if (profile == 5)
            return (slot / 4 + turn / 7 + lane) % 2 == 0;
        if (profile == 6)
            return width >= 12 ? (slot + turn + lane) % 3 != 0 : (turn / 16 + lane) % 3 == 0;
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

    constexpr u32 batch_size(u32 lane, u32 turn) const {
        if (profile >= 4) {
            static constexpr u32 rows[][16]{
                {1, 1, 1, 2, 1, 3, 2, 1, 1, 1, 4, 1, 2, 5, 1, 16},
                {16, 9, 12, 16, 15, 8, 6, 4, 11, 14, 12, 3, 16, 10, 13, 7},
                {3, 2, 1, 1, 2, 3, 1, 2, 12, 13, 14, 16, 15, 12, 15, 16},
            };
            const auto offset = profile == 4   ? turn + 3 * lane
                                : profile == 5 ? 5 * turn + 7 * lane
                                               : turn + 2 * lane;
            return rows[profile - 4][offset % 16];
        }
        static constexpr u32 widths[]{11, 3, 15, 1, 9, 8, 6, 14, 16, 4, 12, 7, 2, 13, 5, 10};
        const auto offset = turn + 7 * lane + 3 * profile + 5 * (turn / 16);
        return widths[offset % 16];
    }

    constexpr Batch batch(u32 lane, u32 turn) const {
        Batch result{batch_size(lane, turn), 0};
        for (u32 slot = 0; slot < result.width; ++slot)
            if (shared(lane, turn, slot, result.width))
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
