#pragma once
#include "protocol/credentials.hpp"

namespace services::fs {
using namespace xc;

// Select exactly one class. A narrower owner mode never falls through
// to broader group or other permissions.
constexpr bool permits(const identity::Credentials &actor, u32 owner, u32 group, u16 mode,
                       unsigned access) {
    const unsigned shift = actor.uid == owner ? 6 : actor.member(group) ? 3 : 0;
    return ((mode >> shift) & access) == access;
}

constexpr bool removable(const identity::Credentials &actor, u32 owner, u16 mode, u32 target) {
    return !(mode & 01000) || actor.uid == owner || actor.uid == target;
}

constexpr Status change_mode(const identity::Credentials &actor, u32 owner, u32 group,
                             bool directory, u64 requested) {
    if (actor.uid != owner || ((requested & 02000) && !actor.member(group)))
        return Status::denied;
    if (requested & ~(directory ? 03777ull : 0777ull))
        return Status::unsupported;
    return Status::ok;
}
} // namespace services::fs
