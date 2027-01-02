#pragma once
#include <xc/boot/roles.hpp>

namespace services {
// The issuer assigns grants at launch. A service replacement preserves
// the client's port handle. Device and backing grants are role-specific.
enum class Slot : xc::u32 {
    manager = 0,
    terminal = 1,
    filesystem = 2,
    echo = 3,
    rtc = 4,
    storage = 5,
    io_ports = 6,
    irq = 7,
    rtc_ports = 8,
    civil_clock = 9,
    custody = 10,
    recovery = 11
};

constexpr xc::u32 index(Slot slot) {
    return xc::u32(slot);
}

inline constexpr auto port_count = index(Slot::rtc) + 1;
inline constexpr xc::usize tmpfs_backing_pages = 129;
static_assert(index(Slot::recovery) < xc::abi::grant_count);

struct Binding {
    xc::units::Profile profile;
    Slot port;
};

// The manager binds the control port. Only the shell receives a
// management badge. init retains all stable port identities.
inline constexpr Binding listeners[] = {
    {xc::units::Profile::terminal, Slot::terminal},
    {xc::units::Profile::filesystem, Slot::filesystem},
    {xc::units::Profile::echo, Slot::echo},
    {xc::units::Profile::rtc, Slot::rtc},
};

constexpr const Binding *binding(xc::units::Profile role) {
    for (const auto &entry : listeners)
        if (entry.profile == role)
            return &entry;
    return nullptr;
}

static_assert([] {
    xc::u32 used = 1u << index(Slot::manager);
    for (const auto &entry : listeners) {
        const auto bit = 1u << index(entry.port);
        if ((used & bit) || binding(entry.profile) != &entry)
            return false;
        used |= bit;
    }
    return used == (1u << port_count) - 1;
}());

enum class Badge : xc::u32 { control = 1, lifecycle = 2 };
} // namespace services
