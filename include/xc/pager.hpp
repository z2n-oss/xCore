#pragma once
#include <xc/abi.hpp>

namespace xc::pager {
// Reserved service protocol. Request IDs belong to a live address-space
// generation. A reply may satisfy only the indicated page and access rights.
inline constexpr u32 version = 1;

struct Fault {
    u32 revision;
    Access access;
    u64 request;
    u64 mapping;
    u64 offset;
    u64 instruction;
};

enum class Action : u32 { supply, zero, reject };

struct Resolution {
    u32 revision;
    Action action;
    u64 request;
    u64 mapping;
    u64 offset;
    Access access;
    Status status;
    // A supply response attaches a memory capability via the event transport.
};

static_assert(sizeof(Fault) == 40 && sizeof(Resolution) == 40);
} // namespace xc::pager
