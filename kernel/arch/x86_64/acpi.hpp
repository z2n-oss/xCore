#pragma once
#include "platform.hpp"
#include <expected>

namespace kernel::arch {
// The q35 profile assigns devices on segment zero, root bus zero.
// A DRHD can enumerate individual functions instead of covering a segment.
struct Remapper {
    u64 registers{}, ecam{};
    u16 ioapic_source{};
    u8 host_width{};
    u64 functions[4]{};

    bool covers(u8 function) const {
        return functions[function / 64] & (u64{1} << (function % 64));
    }
};

Remapper decode_remapper(Bytes mcfg, Bytes dmar, u8 ioapic_id);

struct Topology {
    // Physical xAPIC destination 255 is reserved for broadcast.
    static constexpr unsigned broadcast = 255;
    u8 *ids{};
    unsigned count{};
    u64 lapic{};
    u64 ioapic{};

    struct Route {
        u32 pin, flags;
    };

    Route isa[irq_count]{};
    u8 ioapic_id{};
    Remapper remapper{};
};

// The checksummed MADT payload begins after the ACPI table header.
std::expected<Topology, const char *> decode_madt(Bytes payload);
Topology discover(u64 rsdp);
} // namespace kernel::arch
