#pragma once
#include <xc/base.hpp>

namespace xc::boot {
// xCore Boot Protocol, x86-64 profile. All address fields are physical.
// The only firmware-specific translation lives in the selected adapter.
inline constexpr u64 kernel_base = 0xffffffff80000000ull;
inline constexpr u64 direct_base = 0xffff800000000000ull;
inline constexpr u64 physical_limit = 1ull << 32;
inline constexpr u64 kernel_limit = kernel_base + (64ull << 20);

struct Range {
    u64 start;
    u64 size;

    bool valid() const {
        return start && size && start % page_size == 0 && size % page_size == 0 &&
               start < physical_limit && size <= physical_limit - start;
    }

    bool overlaps(Range b) const { return start < b.start + b.size && b.start < start + size; }
};

struct Info {
    static constexpr u64 signature = 0x50424358; // XCBP
    static constexpr u16 revision = 1;
    static constexpr usize capacity = 240;

    u64 magic;
    u16 major, minor;
    u32 bytes;
    u64 page_table;
    u64 trampoline;
    u64 rsdp;
    Range kernel;
    Range archive;
    char init[32];
    u32 count;
    u32 reserved;
    Range usable[capacity];

    bool valid() const {
        if (magic != signature || major != revision || count == 0 || count > capacity ||
            bytes < offsetof(Info, usable) + count * sizeof(Range) || bytes > page_size ||
            !Range{page_table, page_size}.valid() || !Range{trampoline, page_size}.valid() ||
            trampoline >= 0x100000 || !rsdp || rsdp >= physical_limit || !kernel.valid() ||
            !archive.valid() || !init[0] || init[31] || kernel.size > kernel_limit - kernel_base)
            return false;
        const Range pinned[] = {kernel, archive, {page_table, page_size}, {trampoline, page_size}};
        for (usize i = 0; i < 4; ++i)
            for (usize j = 0; j < i; ++j)
                if (pinned[i].overlaps(pinned[j]))
                    return false;
        u64 last = 0x100000;
        for (u32 i = 0; i < count; ++i) {
            const auto range = usable[i];
            if (!range.valid() || range.start < last)
                return false;
            for (auto p : pinned)
                if (range.overlaps(p))
                    return false;
            if (range.overlaps({rsdp, 1}))
                return false;
            last = range.start + range.size;
        }
        return true;
    }
};

static_assert(sizeof(Info) <= page_size && offsetof(Info, usable) == 112);
} // namespace xc::boot
