#pragma once
#include <xc/abi.hpp>
#include <xc/boot/protocol.hpp>

namespace kernel::vm {
struct Region;
}

namespace kernel::arch {
struct Topology;

namespace pci {
using namespace xc;

// Only a fenced domain can release its table frames and the pinned region.
struct Domain {
    u64 context{}, root{};
    vm::Region *region{};
};

bool initialize_remapper(const boot::Info &info, const Topology &topology);
Status attach(Domain &domain, u16 requester, unsigned line, vm::Region &region);
bool detach(Domain &domain, u16 requester, unsigned line, bool stopped);
// The first 4 GiB contain the interrupt request window. Only endpoints
// with 64-bit queue addresses can use this profile.
inline constexpr u64 first_iova = u64{1} << 32;
} // namespace pci
} // namespace kernel::arch
