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
inline constexpr usize backing_pages = 144;
} // namespace fs
} // namespace services
