#pragma once
#include "message.hpp"

namespace services {
enum class FileOp : u32 {
    stat = 6,
    list = 7,
    create = 8,
    mkdir = 9,
    write = 10,
    append = 11,
    read = 12,
    remove = 13,
    rmdir = 14,
    rename = 32,
    remove_any,
    open,
    extent,
    read_at,
    write_at,
    append_at
};

namespace fs {
inline constexpr usize path_size = 64;
inline constexpr usize payload = abi::max_text - path_size;
inline constexpr usize name_size = 32;
static_assert(2 * path_size <= abi::max_text);

// Open binds a single client lease to a file and these access bits.
// The kernel associates that handle with the calling process on every use.
// A read or write carries a lease, position and byte count in args[0..2].
// Bytes beyond the inline limit use an attached mapping instead of text.
enum Open : u64 {
    readable = 1,
    writable = 2,
    access_mask = readable | writable,
    create = 4,
    exclusive = 8,
    truncate = 16
};

constexpr bool valid_open(u64 flags) {
    return (flags & access_mask) && !(flags & ~(access_mask | create | exclusive | truncate)) &&
           (!(flags & exclusive) || (flags & create)) &&
           (!(flags & truncate) || (flags & writable));
}

// A listing returns only complete rows. The first argument names the
// next ordinal to inspect. A zero continuation ends the scan.
struct Entry {
    u64 size{};
    char name[name_size]{};
    u8 directory{};
    u8 reserved[7]{};
};

static_assert(sizeof(Entry) == 48);
inline constexpr usize entries_per_reply = abi::max_text / sizeof(Entry);
} // namespace fs
} // namespace services
