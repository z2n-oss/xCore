#pragma once
#include <xc/result.hpp>

namespace services::fs {
using namespace xc;

// Offsets are page aligned. A successful population or enumeration also
// installs this writer's translation. Never fault in a hole to inspect it.
struct Backing {
    u8 *base;
    usize bytes;

    Status populate(u64 offset) const;
    Status discard(u64 offset) const;
    Result<u64> next(u64 offset) const;
};

} // namespace services::fs
