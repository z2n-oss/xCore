#pragma once
#include "platform.hpp"

namespace kernel::arch {
struct Topology {
    u32 ids[max_cpus]{};
    unsigned count{};
    u64 lapic{};
    u64 ioapic{};
    u32 serial_pin{4};
    u32 serial_flags{};
};

Topology discover(u64 rsdp);
} // namespace kernel::arch
