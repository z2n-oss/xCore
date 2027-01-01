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
    rmdir = 14
};

namespace fs {
inline constexpr usize path_size = 64;
inline constexpr usize payload = abi::max_text - path_size;
inline constexpr usize name_size = 32;

// A listing returns only complete rows. The first argument names the
// next slot to inspect. A zero continuation ends the scan.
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
