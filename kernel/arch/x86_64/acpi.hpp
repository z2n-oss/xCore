#pragma once
#include "platform.hpp"

namespace kernel::arch {
struct Topology {
    u32 ids[max_cpus]{};
    unsigned count{};
    u64 lapic{};
    u64 ioapic{};

    struct Route {
        u32 pin, flags;
    };

    Route isa[irq_count]{};
};

Topology discover(u64 rsdp);
} // namespace kernel::arch
