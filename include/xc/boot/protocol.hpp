#pragma once
#include <xc/base.hpp>

namespace xc::boot {
// xCore Boot Protocol, x86-64 profile. All address fields are physical.
// The only firmware-specific translation lives in the selected adapter.
inline constexpr u64 kernel_base = 0xffffffff80000000ull;
inline constexpr u64 direct_base = 0xffff800000000000ull;
inline constexpr u64 kernel_limit = kernel_base + (64ull << 20);
// Only the transition objects must be addressable by the startup code.
// RAM may occupy the whole direct window in PML4 entries 256 through 508.
inline constexpr u64 startup_limit = 1ull << 32;
inline constexpr u64 physical_limit = (509ull - 256) << 39;

struct Range {
    u64 start;
    u64 size;

    bool valid(u64 limit = physical_limit) const {
        return start && size && start % page_size == 0 && size % page_size == 0 && start < limit &&
               size <= limit - start;
    }

    bool overlaps(Range b) const { return start < b.start + b.size && b.start < start + size; }
};

struct Info {
    static constexpr u64 signature = 0x50424358; // XCBP
    static constexpr u16 revision = 3;

    u64 magic;
    u16 major, minor;
    u32 bytes;
    u64 page_table;
    u64 trampoline;
    u64 rsdp;
    Range kernel;
    Range payload;
    Range root; // Exact file bytes inside the immutable payload.
    u32 count;
    u32 reserved;
    Range inventory;

    // The adapter uses its identity mapping. The kernel uses the direct
    // mapping. Validate the full extent before reading the first range.
    bool valid(u64 address, const Range *ranges) const {
        if (magic != signature || major != revision || bytes < sizeof(Info) || bytes > page_size ||
            !count || !ranges || count > inventory.size / sizeof(Range) || trampoline >= 0x100000 ||
            !rsdp || rsdp >= startup_limit || kernel.size > kernel_limit - kernel_base)
            return false;
        const Range pinned[] = {kernel,
                                payload,
                                {page_table, page_size},
                                {trampoline, page_size},
                                {address, page_size},
                                inventory};
        for (usize i = 0; i < sizeof(pinned) / sizeof(Range); ++i) {
            if (!pinned[i].valid(startup_limit) || pinned[i].overlaps({rsdp, 1}))
                return false;
            for (usize j = 0; j < i; ++j)
                if (pinned[i].overlaps(pinned[j]))
                    return false;
        }
        // Only the payload owns pages. The root borrows a nonempty byte
        // range, which can end partway through its last page.
        if (root.start % page_size || root.start < payload.start || !root.size ||
            root.size > payload.size || root.start - payload.start > payload.size - root.size)
            return false;
        u64 last = 0x100000;
        for (u32 i = 0; i < count; ++i) {
            const auto range = ranges[i];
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

static_assert(sizeof(Info) == 112 && offsetof(Info, payload) == 56 && offsetof(Info, root) == 72 &&
              offsetof(Info, inventory) == 96);
} // namespace xc::boot
