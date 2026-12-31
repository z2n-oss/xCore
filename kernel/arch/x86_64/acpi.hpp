#pragma once
#include "platform.hpp"
#include <expected>

namespace kernel::arch {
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
};

// The checksummed MADT payload begins after the ACPI table header.
std::expected<Topology, const char *> decode_madt(Bytes payload);
Topology discover(u64 rsdp);
} // namespace kernel::arch
