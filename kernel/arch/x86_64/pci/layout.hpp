#pragma once
#include "registers.hpp"
#include <xc/boot/protocol.hpp>

namespace kernel::arch::pci {
inline constexpr unsigned bar_count = 6;

struct Capabilities {
    u8 express{}, msix{};

    static Capabilities read(Registers config) {
        Capabilities result;
        if (!(config.read<u16>(6) & (1u << 4)))
            return {};
        u64 visited = 0;
        for (u8 at = config.read<u8>(0x34); at; at = config.read<u8>(at + 1)) {
            if (at < 0x40 || at % 4)
                return {};
            const u64 bit = u64{1} << (at / 4);
            if (visited & bit)
                return {};
            visited |= bit;
            const auto id = config.read<u8>(at);
            if (id != 0x10 && id != 0x11)
                continue;
            auto &slot = id == 0x10 ? result.express : result.msix;
            // The control and status fields we trust span three dwords.
            // Reject another header in those words in either list order.
            if (slot || at > 0xf4 || (visited & (bit * 6)))
                return {};
            visited |= bit * 6;
            slot = at;
        }
        return result;
    }
};

struct Window {
    unsigned bar{};
    u64 offset{}, bytes{};

    static constexpr Window decode(u32 location, u64 bytes) {
        return {location & 7u, location & ~7u, bytes};
    }

    constexpr bool inside(u64 size) const {
        return bar < bar_count && offset <= size && bytes <= size - offset;
    }

    // Only after both ranges have passed their bounds checks.
    constexpr bool overlaps(Window other) const {
        return bar == other.bar && offset < other.offset + other.bytes &&
               other.offset < offset + bytes;
    }
};

struct Layout {
    boot::Range bars[bar_count]{};
    Window table{}, pending{};

    constexpr bool valid() const {
        return table.bar < bar_count && pending.bar < bar_count &&
               table.inside(bars[table.bar].size) && pending.inside(bars[pending.bar].size) &&
               !table.overlaps(pending);
    }

    static constexpr bool aligned(u64 offset, u64 width) {
        return (width == 1 || width == 2 || width == 4 || width == 8) && !(offset % width);
    }

    constexpr bool permits(u64 bar, u64 offset, u64 width) const {
        const Window access{u32(bar), offset, width};
        return bar < bar_count && aligned(offset, width) && access.inside(bars[bar].size) &&
               !table.overlaps(access) && !pending.overlaps(access);
    }
};
} // namespace kernel::arch::pci
