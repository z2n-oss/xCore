#pragma once
#include "acpi.hpp"
#include "log.hpp"

namespace kernel::arch::xapic {
// Flat logical destinations have eight independent bits. Enable this
// mode only if every online processor has a unique bit. Larger systems
// use physical IDs exclusively, apart from the architectural shorthand.
constexpr unsigned flat_bits = 8;

constexpr u32 logical_id(unsigned cpu, unsigned count) {
    return count <= flat_bits ? u32{1} << (24 + cpu) : 0;
}

// A word describes logical CPU indices [base, base + 64). Only a word
// covering the entire machine can represent an all-peer broadcast.
template <class Emit>
unsigned notify(const Topology &topology, unsigned self, u64 targets, unsigned base,
                unsigned vector, Emit emit) {
    if (base % 64 || base >= topology.count || self >= topology.count)
        panic("invalid CPU word");
    const auto valid = ~u64{} >> (64 - min(64, topology.count - base));
    if (targets & ~valid)
        panic("invalid IPI target");
    const auto local = self >= base && self - base < 64 ? u64{1} << (self - base) : 0;
    targets &= ~local;
    if (!targets)
        return 0;
    if (topology.count <= 64 && targets == (valid & ~local)) {
        emit(0, (3u << 18) | vector);
        return 1;
    }
    if (topology.count <= flat_bits && (targets & (targets - 1))) {
        emit(u32(targets), (1u << 11) | vector);
        return 1;
    }
    unsigned sent = 0;
    for (; targets; targets &= targets - 1) {
        emit(topology.ids[base + __builtin_ctzll(targets)], vector);
        ++sent;
    }
    return sent;
}
} // namespace kernel::arch::xapic
