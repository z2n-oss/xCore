#include "sparse.hpp"

namespace services::fs {
Status Backing::populate(u64 offset) const {
    auto &disk = *Volume::devices.at(base);
    if (offset % page_size || offset >= bytes)
        throw std::runtime_error("invalid population");
    if (disk.pages.contains(offset))
        return Status::ok;
    if (!disk.allowance || mprotect(base + offset, page_size, PROT_READ | PROT_WRITE))
        return Status::no_memory;
    if (disk.allowance > 0)
        --disk.allowance;
    memset(base + offset, 0, page_size);
    disk.pages.insert(offset);
    return Status::ok;
}

Status Backing::discard(u64 offset) const {
    auto &disk = *Volume::devices.at(base);
    if (!disk.pages.erase(offset) || mprotect(base + offset, page_size, PROT_NONE))
        throw std::runtime_error("invalid discard");
    return Status::ok;
}

Result<u64> Backing::next(u64 offset) const {
    const auto &disk = *Volume::devices.at(base);
    if (offset % page_size || offset >= bytes)
        throw std::runtime_error("invalid scan");
    if (disk.fail_scan)
        return std::unexpected(Status::no_memory);
    const auto it = disk.pages.lower_bound(offset);
    if (it == disk.pages.end())
        return std::unexpected(Status::missing);
    return *it;
}
} // namespace services::fs
