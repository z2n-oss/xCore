#pragma once
#include <xc/abi.hpp>

namespace services {
// The issuer assigns grants at launch. A service replacement preserves
// the client's port handle. Device and backing grants are role-specific.
enum class Slot : xc::u32 {
    manager = 0,
    terminal = 1,
    filesystem = 2,
    echo = 3,
    storage = 4,
    io_ports = 5,
    irq = 6
};

constexpr xc::u32 index(Slot slot) {
    return xc::u32(slot);
}

inline constexpr auto port_count = index(Slot::echo) + 1;
static_assert(index(Slot::irq) < xc::abi::grant_count);

enum class Badge : xc::u32 { control = 1, lifecycle = 2 };
} // namespace services
