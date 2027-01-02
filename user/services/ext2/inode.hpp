#pragma once
#include "format.hpp"

namespace services::ext2 {
inline constexpr u32 root_inode = 2;
inline constexpr u16 mode_type = 0170000, mode_directory = 0040000, mode_regular = 0100000,
                     mode_symlink = 0120000;

// A working copy for one request. Re-read after any other edit of the same inode.
struct Inode {
    u32 number{}, generation{}, uid{}, gid{}, atime{}, mtime{}, ctime{}, sectors{}, flags{};
    u16 mode{}, links{};
    u64 size{};
    u32 blocks[15]{};

    bool directory() const { return (mode & mode_type) == mode_directory; }

    bool regular() const { return (mode & mode_type) == mode_regular; }

    bool symlink() const { return (mode & mode_type) == mode_symlink; }
};
} // namespace services::ext2
