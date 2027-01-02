#pragma once
#include <xc/text.hpp>

namespace xc::units {
// Bootstrap slots have a fixed ABI, and only the corresponding trusted image
// can use that role. Additional services receive no hardware or control grants.
enum class Profile { regular, terminal, filesystem, echo, rtc, block, volume, identity, shell };

struct Binding {
    const char *unit;
    const char *image;
    Profile role;
};

inline constexpr Binding bootstrap[]{
    {"serial", "serial", Profile::terminal}, {"tmpfs", "tmpfs", Profile::filesystem},
    {"echo", "echod", Profile::echo},        {"rtc", "rtc", Profile::rtc},
    {"block", "block", Profile::block},      {"ext2", "ext2", Profile::volume},
    {"fat32", "fat32", Profile::volume},     {"identity", "identity", Profile::identity},
    {"shell", "shell", Profile::shell},
};

constexpr const Binding *bootstrap_unit(const char *name) {
    for (const auto &entry : bootstrap)
        if (equal(entry.unit, name))
            return &entry;
    return nullptr;
}

constexpr Profile profile(const char *name) {
    const auto *entry = bootstrap_unit(name);
    return entry ? entry->role : Profile::regular;
}

constexpr bool reserved(const char *image) {
    for (const auto &entry : bootstrap)
        if (equal(entry.image, image))
            return true;
    return equal(image, "init") || equal(image, "manager") || equal(image, "ld-xcore");
}

constexpr bool console_role(Profile role) {
    return role == Profile::terminal || role == Profile::shell;
}
} // namespace xc::units
