#include "transport.hpp"
#include "leases.hpp"

namespace services::fs {
Status Leases::bind(abi::ReplyToken token, Handle handle, u64 key) {
    auto bound = lease_key(token, handle, key);
    return bound ? Status::ok : bound.error();
}

Result<bool> Leases::live(u64 key) {
    return leased(key);
}

Status SectorIO::read(u64 lba, void *buffer, usize count) {
    auto &wire = *static_cast<Transport *>(context);
    return wire.device.read(lba, static_cast<u8 *>(buffer), count, wire.until);
}

Status SectorIO::write(u64 lba, const void *buffer, usize count) {
    auto &wire = *static_cast<Transport *>(context);
    return wire.device.write(lba, static_cast<const u8 *>(buffer), count, wire.until);
}

Status SectorIO::flush() {
    auto &wire = *static_cast<Transport *>(context);
    return wire.device.flush(wire.until);
}
} // namespace services::fs
