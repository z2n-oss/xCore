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
    append_at,
    sync
};

namespace fs {
inline constexpr usize path_size = 64;
inline constexpr usize payload = abi::max_text - path_size;
inline constexpr usize name_size = 32;
// A path grant can carry two terminated names for rename. Each name
// occupies at most a page. The FAT component limit is measured in UTF-16.
inline constexpr usize max_path = page_size;
inline constexpr usize long_name_size = 255 * 3 + 1;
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

// Paths within path_size use text, with a second field for the payload or
// rename target. A FAT request can attach packed NUL-terminated paths with
// byte lengths in args[2..3] and carry the payload at the start of text.
// A FAT listing returns one name, with the next cursor, size, directory bit
// and byte length in args[0..3]. A zero text length with a nonzero name
// length means the service wrote into the caller's read-write path grant.
//
// A tmpfs listing returns complete rows and its next cursor in args[0].
// A zero cursor ends either scan.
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
