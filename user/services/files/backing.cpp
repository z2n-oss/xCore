#include "backing.hpp"
#include <xc/objects.hpp>

namespace services::fs {
Status Backing::populate(u64 offset) const {
    return populate_page(u64(base) + offset);
}

Status Backing::discard(u64 offset) const {
    return discard_page(u64(base) + offset);
}

Result<u64> Backing::next(u64 offset) const {
    return next_resident(u64(base) + offset).transform([&](u64 next) { return next - u64(base); });
}
} // namespace services::fs
