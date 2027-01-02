#pragma once
#include "disk.hpp"

namespace services::ext2 {
struct Entry {
    u32 number{};
    char name[256]{};
};

// Operations edit records in one directory. The namespace owner manages
// access checks, parentage, link counts and multi-directory transactions.
class Directory {
    Disk &disk_;
    Status change(Inode &parent, const char *name, const Inode *child);

  public:
    explicit Directory(Disk &disk) : disk_(disk) {}

    Result<u32> lookup(const Inode &directory, const char *name);
    Result<Entry> next(const Inode &directory, u64 &cursor);
    Result<bool> empty(const Inode &directory);
    Status initialize(Inode &child, const Inode &parent);
    Status insert(Inode &parent, const char *name, const Inode &child);
    Status replace(Inode &parent, const char *name, const Inode &child);
    Status erase(Inode &parent, const char *name);
    // Revalidate the record ending at the cursor from next(). Deletion
    // preserves this boundary, so a sweep can continue without restarting.
    Status erase_at(Inode &parent, u64 cursor, const char *name, u32 expected);
};
} // namespace services::ext2
