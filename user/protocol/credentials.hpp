#pragma once
#include <xc/abi.hpp>

namespace services::identity {
using namespace xc;

inline constexpr u32 anonymous = UINT32_MAX;
inline constexpr usize name_size = 32;
inline constexpr char published[] = "/etc/accounts";
inline constexpr char staged[] = "/etc/accounts.new";

constexpr bool valid_name(const char *name) noexcept {
    if (!name)
        return false;
    for (usize i = 0; i < name_size; ++i) {
        const char c = name[i];
        if (!c)
            return i != 0;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_')
            continue;
        if (!i || !((c >= '0' && c <= '9') || c == '.' || c == '-'))
            return false;
    }
    return false;
}

// Borrowed for one operation. The public projection contains no verifier.
struct Credentials {
    Subject subject{};
    u32 uid{anonymous}, gid{anonymous};
    const u32 *groups{};
    usize count{};
    bool administrator{};
    const char *name{};

    constexpr bool member(u32 group) const {
        if (gid == group)
            return true;
        usize first = 0, end = count;
        while (first < end) {
            const usize mid = first + (end - first) / 2;
            if (groups[mid] < group)
                first = mid + 1;
            else
                end = mid;
        }
        return first < count && groups[first] == group;
    }
};
} // namespace services::identity
