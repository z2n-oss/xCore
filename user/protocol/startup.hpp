#pragma once
#include <xc/boot/roles.hpp>

namespace services {
// The issuer assigns grants at launch. A service replacement preserves
// the client's port handle. Device and backing grants are role-specific.
enum class Slot : xc::u32 {
    manager,
    terminal,
    filesystem,
    echo,
    rtc,
    block,
    root,
    identity,
    storage,
    io_ports,
    irq,
    rtc_ports,
    civil_clock,
    custody,
    device,
    volume_state,
    recovery,
    sessions
};

constexpr xc::u32 index(Slot slot) {
    return xc::u32(slot);
}

inline constexpr auto port_count = index(Slot::identity) + 1;
static_assert(index(Slot::sessions) < xc::abi::grant_count);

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
    {xc::units::Profile::block, Slot::block},
    {xc::units::Profile::volume, Slot::root},
    {xc::units::Profile::identity, Slot::identity},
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

enum class Badge : xc::u32 { control = 1, lifecycle = 2, block = 3, accounts = 4 };
} // namespace services
