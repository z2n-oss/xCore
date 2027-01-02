#pragma once
#include "volume.hpp"

namespace services::fat32::media {
constexpr usize units_per_slot = 13, max_long_slots = 20;
using LongUnits = u16[units_per_slot * max_long_slots];
using ShortName = u8[11];

struct Component {
    const char *text{};
    usize length{};

    bool matches(const char *name) const;
    Result<usize> encode(u16 *units = nullptr) const;
    // A zero suffix requires an exact 8.3 spelling. Nonzero suffixes
    // produce a legal short alias for a long name.
    bool alias(ShortName &out, u32 suffix = 0) const;
};

u8 checksum(const u8 *entry);
void short_name(const u8 *entry, char *out);
void long_slot(u8 *entry, const LongUnits &name, usize length, u8 index, u8 sum);

struct LongName {
    LongUnits units;
    u8 expected{}, slots{}, sum{};

    void consume(const u8 *entry);
    bool decode(const u8 *short_entry, char *name) const;
};
} // namespace services::fat32::media
