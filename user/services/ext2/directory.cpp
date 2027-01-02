#include "directory.hpp"
#include <xc/memory.hpp>

namespace services::ext2 {
namespace {
constexpr u8 type(const Inode &node) {
    return node.directory() ? 2 : node.regular() ? 1 : node.symlink() ? 7 : 0;
}

constexpr u32 room(u32 length) {
    return u32(align_up(8 + length, 4));
}

Result<u32> length(const char *name) {
    if (!name || !*name)
        return std::unexpected(Status::invalid);
    u32 n = 0;
    while (name[n]) {
        if (name[n] == '/')
            return std::unexpected(Status::invalid);
        if (n == 255)
            return std::unexpected(Status::too_large);
        ++n;
    }
    return n;
}

bool dot(const char *name) {
    return name[0] == '.' && !name[1];
}

bool parent_name(const char *name) {
    return name[0] == '.' && name[1] == '.' && !name[2];
}

Status readable(Disk &disk, const Inode &node) {
    if (disk.status() != Status::ok)
        return disk.status();
    if (!node.directory())
        return Status::not_directory;
    if (!node.size || node.size % disk.block_size())
        return disk.fail();
    return Status::ok;
}

// Publishing a directory entry confers a persistent name. Recheck the
// target generation at this boundary so a retired slot cannot be relinked.
Status target(Disk &disk, const Inode &node) {
    const auto current = disk.inode(node.number);
    if (!current)
        return current.error();
    if (current->generation != node.generation || type(*current) != type(node))
        return Status::interrupted;
    return Status::ok;
}

// Validate the complete block before editing any part of it. A record never
// crosses a block boundary. Free records may still contain an old name.
struct Block {
    u8 data[page_size];

    Status load(Disk &disk, const Inode &node, u64 base) {
        const auto bytes = disk.block_size();
        auto n = disk.read(node, base, data, bytes);
        if (!n)
            return n.error();
        if (*n != bytes)
            return disk.fail();
        for (u32 i = 0; i < bytes;) {
            auto *p = data + i;
            if (bytes - i < 8)
                return disk.fail();
            const auto number = load32(p);
            const u32 space = load16(p + 4), count = p[6];
            if (space < 8 || space % 4 || space > bytes - i)
                return disk.fail();
            if (number) {
                if (!disk.valid_inode(number) || !count || room(count) > space || p[7] > 7)
                    return disk.fail();
                for (u32 j = 0; j < count; ++j)
                    if (!p[8 + j] || p[8 + j] == '/')
                        return disk.fail();
            }
            const bool self = number && count == 1 && p[8] == '.';
            const bool parent = number && count == 2 && p[8] == '.' && p[9] == '.';
            if (self != (base + i == 0) || parent != (base + i == 12) ||
                (self && (number != node.number || space != 12)) ||
                (parent && node.number == root_inode && number != root_inode) ||
                ((self || parent) && p[7] && p[7] != 2))
                return disk.fail();
            i += space;
        }
        return Status::ok;
    }

    void record(u32 offset, u32 size, const char *name, u32 len, const Inode &target) {
        auto *p = data + offset;
        memset(p, 0, size);
        store32(p, target.number);
        store16(p + 4, u16(size));
        p[6] = u8(len);
        p[7] = type(target);
        memcpy(p + 8, name, len);
    }

    void erase(u32 offset, u32 previous) {
        auto *entry = data + offset;
        const auto span = load16(entry + 4);
        memset(entry, 0, span);
        if (offset) {
            auto *before = data + previous;
            store16(before + 4, u16(load16(before + 4) + span));
        } else {
            store16(entry + 4, span);
        }
    }

    Status store(Disk &disk, Inode &node, u64 base) {
        const auto count = disk.write(node, base, {data, disk.block_size()});
        if (!count)
            return count.error();
        return *count == disk.block_size() ? Status::ok : disk.fail();
    }
};

struct Slot {
    u64 base;
    u32 offset{}, previous{};
};

// An insert must search through the last block for duplicates. Remember
// the first reusable record and reread just its block if needed.
Result<Slot> find(Disk &disk, const Inode &node, const char *name, u32 len, Block &block,
                  bool insert = false) {
    if (auto rc = readable(disk, node); rc != Status::ok)
        return std::unexpected(rc);
    Slot space{node.size};
    const auto bytes = disk.block_size();
    for (u64 base = 0; base < node.size; base += bytes) {
        if (auto rc = block.load(disk, node, base); rc != Status::ok)
            return std::unexpected(rc);
        for (u32 i = 0, prev = 0; i < bytes;) {
            auto *p = block.data + i;
            const auto used = load32(p);
            const u32 span = load16(p + 4);
            if (used && p[6] == len && !memcmp(p + 8, name, len)) {
                if (insert)
                    return std::unexpected(Status::conflict);
                return Slot{base, i, prev};
            }
            if (insert && space.base == node.size && span >= room(len) + (used ? room(p[6]) : 0))
                space = {base, i, prev};
            prev = i;
            i += span;
        }
    }
    if (!insert)
        return std::unexpected(Status::missing);
    if (space.base + bytes < node.size) {
        if (auto rc = block.load(disk, node, space.base); rc != Status::ok)
            return std::unexpected(rc);
    }
    return space;
}
} // namespace

Result<u32> Directory::lookup(const Inode &directory, const char *name) {
    const auto len = length(name);
    if (!len)
        return std::unexpected(len.error());
    Block block;
    const auto slot = find(disk_, directory, name, *len, block);
    if (!slot)
        return std::unexpected(slot.error());
    return load32(block.data + slot->offset);
}

Result<Entry> Directory::next(const Inode &directory, u64 &cursor) {
    if (auto rc = readable(disk_, directory); rc != Status::ok)
        return std::unexpected(rc);
    if (cursor > directory.size)
        return std::unexpected(Status::invalid);
    const auto bytes = disk_.block_size();
    Block block;
    while (cursor < directory.size) {
        const auto base = align_down(cursor, bytes);
        if (auto rc = block.load(disk_, directory, base); rc != Status::ok)
            return std::unexpected(rc);
        u32 i = 0;
        while (i < cursor - base)
            i += load16(block.data + i + 4);
        if (i != cursor - base)
            return std::unexpected(Status::invalid);
        while (i < bytes) {
            const auto *p = block.data + i;
            i += load16(p + 4);
            cursor = base + i;
            if (auto number = load32(p)) {
                Entry entry{number};
                memcpy(entry.name, p + 8, p[6]);
                return entry;
            }
        }
    }
    return std::unexpected(Status::missing);
}

Result<bool> Directory::empty(const Inode &directory) {
    // '..' can occupy all remaining space, so take its actual end.
    u64 cursor = 12;
    auto parent = next(directory, cursor);
    if (!parent)
        return std::unexpected(parent.error());
    auto item = next(directory, cursor);
    if (!item && item.error() != Status::missing)
        return std::unexpected(item.error());
    return !item;
}

Status Directory::initialize(Inode &child, const Inode &parent) {
    if (disk_.status() != Status::ok)
        return disk_.status();
    if (!child.directory() || !parent.directory())
        return Status::not_directory;
    if (child.size || child.number == parent.number || !disk_.valid_inode(parent.number))
        return Status::invalid;
    if (auto rc = target(disk_, parent); rc != Status::ok)
        return rc;
    Block block;
    block.record(0, 12, ".", 1, child);
    block.record(12, disk_.block_size() - 12, "..", 2, parent);
    return block.store(disk_, child, 0);
}

Status Directory::insert(Inode &parent, const char *name, const Inode &child) {
    const auto len = length(name);
    if (!len)
        return len.error();
    if (dot(name) || parent_name(name) || !type(child) || child.number == parent.number ||
        !disk_.valid_inode(child.number))
        return Status::invalid;
    Block block;
    const auto slot = find(disk_, parent, name, *len, block, true);
    if (!slot)
        return slot.error();
    if (auto rc = target(disk_, child); rc != Status::ok)
        return rc;
    u32 start = slot->offset, available = disk_.block_size();
    if (slot->base < parent.size) {
        auto *p = block.data + start;
        available = load16(p + 4);
        if (load32(p)) {
            const auto needed = room(p[6]);
            store16(p + 4, u16(needed));
            start += needed;
            available -= needed;
        }
    }
    block.record(start, available, name, *len, child);
    return block.store(disk_, parent, slot->base);
}

Status Directory::change(Inode &parent, const char *name, const Inode *child) {
    const auto len = length(name);
    if (!len)
        return len.error();
    const bool up = parent_name(name);
    if (dot(name) || (up && (!child || !child->directory() || parent.number == root_inode)) ||
        (child && (!disk_.valid_inode(child->number) || !type(*child) ||
                   (!up && child->number == parent.number))))
        return Status::invalid;
    Block block;
    const auto slot = find(disk_, parent, name, *len, block);
    if (!slot)
        return slot.error();
    auto *entry = block.data + slot->offset;
    if (child) {
        if (auto rc = target(disk_, *child); rc != Status::ok)
            return rc;
        store32(entry, child->number);
        entry[7] = type(*child);
    } else {
        block.erase(slot->offset, slot->previous);
    }
    return block.store(disk_, parent, slot->base);
}

Status Directory::replace(Inode &parent, const char *name, const Inode &child) {
    return change(parent, name, &child);
}

Status Directory::erase(Inode &parent, const char *name) {
    return change(parent, name, nullptr);
}

Status Directory::erase_at(Inode &parent, u64 cursor, const char *name, u32 expected) {
    const auto len = length(name);
    if (!len)
        return len.error();
    if (auto rc = readable(disk_, parent); rc != Status::ok)
        return rc;
    if (!cursor || cursor > parent.size || !disk_.valid_inode(expected) || dot(name) ||
        parent_name(name))
        return Status::invalid;
    const auto base = align_down(cursor - 1, disk_.block_size());
    Block block;
    if (auto rc = block.load(disk_, parent, base); rc != Status::ok)
        return rc;
    u32 offset = 0, previous = 0;
    while (offset + load16(block.data + offset + 4) < cursor - base) {
        previous = offset;
        offset += load16(block.data + offset + 4);
    }
    const auto *p = block.data + offset;
    if (offset + load16(p + 4) != cursor - base || load32(p) != expected || p[6] != *len ||
        memcmp(p + 8, name, *len))
        return Status::interrupted;
    block.erase(offset, previous);
    return block.store(disk_, parent, base);
}
} // namespace services::ext2
