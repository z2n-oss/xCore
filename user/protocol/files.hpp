#pragma once
#include "message.hpp"
#include <xc/memory.hpp>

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
    sync,
    attributes,
    lstat,
    fstat,
    chmod,
    link,
    symlink,
    readlink,
    home,
    volume,
    enter, // Check search and return the resolved directory name.
    clear  // Truncate an open file to zero through a writable lease.
};

namespace fs {
inline constexpr usize path_size = 64;
inline constexpr usize payload = abi::max_text - path_size;
inline constexpr usize name_size = 32;
// A path grant can carry two terminated names for a namespace edit. Each name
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

// Presence distinguishes a caller requesting mode 0000 from one that
// accepts the native default. The server validates the entire input word.
inline constexpr u64 has_mode = 1ull << 25;
inline constexpr u64 mode_mask = has_mode | (0777ull << 16);

constexpr u64 with_mode(u64 options, u16 requested) {
    return options | has_mode | (u64(requested & 0777) << 16);
}

constexpr u16 mode(u64 options, u16 fallback) {
    return options & has_mode ? (options >> 16) & 0777 : fallback;
}

constexpr u64 flags(u64 options) {
    return options & ~mode_mask;
}

// These operations can return a name longer than inline IPC text.
// An attached path grant doubles as the output buffer after snapshot.
constexpr bool returns_path(FileOp op) {
    return op == FileOp::list || op == FileOp::readlink || op == FileOp::enter;
}

constexpr bool valid_mode(u64 options) {
    return !options || (options & has_mode && !(options & ~mode_mask));
}

constexpr bool valid_open(u64 options) {
    const auto bits = flags(options);
    return (bits & access_mask) && !(bits & ~(access_mask | create | exclusive | truncate)) &&
           (!(bits & exclusive) || (bits & create)) && (!(bits & truncate) || (bits & writable)) &&
           (options == bits || ((bits & create) && valid_mode(options & mode_mask)));
}

// These requests carry only a lease in args[0]. Neither resolves a name.
constexpr bool lease_control(FileOp op) {
    return op == FileOp::fstat || op == FileOp::clear;
}

constexpr bool valid_lease_control(const Message &call, Handle memory) {
    return !memory && !call.length && !call.args[1] && !call.args[2] && !call.args[3];
}

// Taken at successful open. The owner-local identity is comparable
// while the leases are live. Neither size nor mode grants authority.
struct OpenInfo {
    u64 object, size;
    u16 permissions;
};

inline Message opened(OpenInfo info) {
    Message out{};
    out.args[0] = info.object;
    out.args[1] = info.size;
    out.args[2] = info.permissions;
    return out;
}

struct Metadata {
    u64 inode{}, size{}, blocks{}; // blocks count 512-byte units
    u32 uid{}, gid{}, mode{}, links{}, atime{}, mtime{}, ctime{}, block_size{};
};

inline void describe(Message &reply, const Metadata &attributes) {
    static_assert(sizeof(attributes) <= sizeof(reply.text));
    reply.args[0] = (attributes.mode & 0170000) == 0040000;
    reply.args[1] = attributes.size;
    memcpy(reply.text, &attributes, sizeof(attributes));
    reply.length = sizeof(attributes);
}

// Paths within path_size use text, with a second field for the payload or
// second name. A disk request can attach packed NUL-terminated paths with
// byte lengths in args[2..3] and carry the payload at the start of text.
// A disk listing returns one name, with the next cursor, size, directory bit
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
