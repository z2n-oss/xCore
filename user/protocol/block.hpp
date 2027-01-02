#pragma once
#include "message.hpp"

namespace services {
enum class BlockOp : u32 { info, read, write, flush };

namespace block {
inline constexpr u32 sector_bytes = 512;
inline constexpr u64 read_only = 1u << 0;
inline constexpr u64 flush = 1u << 1;

// info returns capacity in sectors, sector bytes, maximum sector count
// per transfer and flags. Both info and flush take empty requests.
// read needs a writable grant. write only needs read permission.
// A successful transfer replies with the completed sector count in args[0].
constexpr Message transfer(BlockOp op, u64 sector, u64 count, u64 byte_offset = 0) {
    auto request = message(op);
    request.args[0] = sector;
    request.args[1] = count;
    request.args[2] = byte_offset;
    return request;
}
} // namespace block
} // namespace services
