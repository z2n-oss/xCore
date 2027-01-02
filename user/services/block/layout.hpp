#pragma once
#include <xc/result.hpp>
#include <bit>

namespace virtio {
using namespace xc;

// Virtio 1.2, PCI transport. Every access still passes the kernel's BAR
// bounds check. A capability can describe more space than this driver uses.
struct Window {
    u32 bar{}, offset{}, length{};
};

struct Layout {
    Window common, notify, device;
    u32 multiplier{};

    [[nodiscard]] constexpr Result<u64> doorbell(u16 queue_offset) const {
        const u64 relative = u64(queue_offset) * multiplier;
        if (relative + sizeof(u16) > notify.length)
            return std::unexpected(Status::invalid);
        return u64(notify.offset) + relative;
    }
};

// Walk only the conventional PCI capability list. Retain the first usable
// instance of each region and skip reserved types and BARs.
[[nodiscard]] Result<Layout> discover(auto read) {
    auto identity = read(0, 4);
    if (!identity)
        return std::unexpected(identity.error());
    // Both IDs can expose the modern transport. Never use the legacy BAR.
    if (*identity == 0x1001'1af4) {
        auto subsystem = read(0x2e, 2);
        if (!subsystem || *subsystem != 2)
            return std::unexpected(Status::unsupported);
    } else if (*identity != 0x1042'1af4) {
        return std::unexpected(Status::unsupported);
    }
    auto status = read(6, 2);
    auto head = read(0x34, 1);
    if (!status || !head || !(*status & (1u << 4)))
        return std::unexpected(Status::unsupported);
    Layout layout{};
    u64 visited{};
    for (u32 next = *head; next;) {
        const auto offset = next;
        if (offset < 0x40 || offset > 0xfc || (offset & 3))
            return std::unexpected(Status::invalid);
        const auto bit = u64{1} << (offset / 4);
        if (visited & bit)
            return std::unexpected(Status::invalid);
        visited |= bit;
        auto header = read(offset, 4);
        if (!header)
            return std::unexpected(header.error());
        next = u8(*header >> 8);
        if (u8(*header) != 9)
            continue;
        const u8 type = *header >> 24;
        Window *region = type == 1   ? &layout.common
                         : type == 2 ? &layout.notify
                         : type == 4 ? &layout.device
                                     : nullptr;
        if (!region || region->length)
            continue;
        const u8 length = *header >> 16;
        if (length < (type == 2 ? 20 : 16) || offset + length > 256)
            return std::unexpected(Status::invalid);
        auto bar = read(offset + 4, 1);
        if (!bar)
            return std::unexpected(bar.error());
        if (*bar >= 6)
            continue;
        auto base = read(offset + 8, 4);
        auto bytes = read(offset + 12, 4);
        if (!base || !bytes)
            return std::unexpected(Status::fault);
        const u32 minimum = type == 1 ? 56 : type == 2 ? 2 : 8;
        if (*bytes < minimum || (*base & (type == 2 ? 1 : 3)))
            return std::unexpected(Status::invalid);
        *region = {*bar, *base, *bytes};
        if (type == 2) {
            auto scale = read(offset + 16, 4);
            if (!scale || (*scale && (*scale == 1 || !std::has_single_bit(*scale))))
                return std::unexpected(Status::invalid);
            layout.multiplier = *scale;
        }
    }
    if (!layout.common.length || !layout.notify.length || !layout.device.length)
        return std::unexpected(Status::unsupported);
    return layout;
}
} // namespace virtio
