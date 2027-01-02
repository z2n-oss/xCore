#pragma once
#include <xc/text.hpp>

namespace xc::units {
// Bootstrap slots have a fixed ABI, and only the corresponding trusted image
// can use that role. Additional services receive no hardware or control grants.
enum class Profile { regular, terminal, filesystem, echo, rtc, block, volume, identity, shell };

constexpr Profile profile(const char *name) {
    if (equal(name, "serial"))
        return Profile::terminal;
    if (equal(name, "tmpfs"))
        return Profile::filesystem;
    if (equal(name, "echo"))
        return Profile::echo;
    if (equal(name, "rtc"))
        return Profile::rtc;
    if (equal(name, "block"))
        return Profile::block;
    if (equal(name, "ext2") || equal(name, "fat32"))
        return Profile::volume;
    if (equal(name, "identity"))
        return Profile::identity;
    if (equal(name, "shell"))
        return Profile::shell;
    return Profile::regular;
}

constexpr bool reserved(const char *image) {
    return profile(image) != Profile::regular || equal(image, "init") || equal(image, "manager") ||
           equal(image, "ld-xcore");
}

constexpr bool console_role(Profile role) {
    return role == Profile::terminal || role == Profile::shell;
}
} // namespace xc::units
