#include "disk.hpp"
#include <xc/memory.hpp>
#include <bit>

namespace services::ext2 {
// Prefer the parent's group. The bitmap limits one search operation to a
// filesystem block. Neither the volume nor a process owns a global index.
Result<Disk::Slot> Disk::vacancy(Map map, u32 hint) {
    const bool inode = map == Map::inodes;
    if (!(inode ? free_inodes_ : free_blocks_))
        return std::unexpected(Status::limit);
    u8 bits[page_size];
    u32 index = hint;
    for (u32 visited = 0; visited < groups_; ++visited) {
        auto g = group(index);
        if (!g)
            return std::unexpected(g.error());
        if (++index == groups_)
            index = 0;
        if (!(inode ? g->inodes : g->blocks))
            continue;
        if (load(inode ? g->imap : g->bitmap, bits) != Status::ok)
            return std::unexpected(error_);
        for (u32 i = 0; i < bytes_; i += 8) {
            u64 word;
            memcpy(&word, bits + i, sizeof(word));
            for (u64 available = ~word; available; available &= available - 1) {
                const u32 bit = 8 * i + std::countr_zero(available);
                if (!inode)
                    return Slot{*g, bit, 0};
                const u64 at = u64(g->table) * bytes_ + bit * inode_bytes_;
                u8 record[512];
                if (fetch(at / 512, record) != Status::ok)
                    return std::unexpected(error_);
                const auto generation = load32(record + at % 512 + 100);
                // A generation is part of open-file identity. Never revive
                // an old identity by wrapping a retired slot.
                if (generation != UINT32_MAX)
                    return Slot{*g, bit, generation + 1};
            }
        }
    }
    return std::unexpected(Status::limit);
}

Status Disk::change(Group &g, Map map, u32 bit, bool allocate, bool directory) {
    const bool inode = map == Map::inodes;
    const auto limit = inode ? per_inode_group_ : g.count;
    auto &free = inode ? g.inodes : g.blocks;
    auto &total = inode ? free_inodes_ : free_blocks_;
    if (bit >= limit || (allocate ? !free || !total : free >= limit) ||
        (directory && (allocate ? g.directories >= limit : !g.directories)) ||
        (!inode && metadata(g, g.start + bit)) || (inode && !g.index && bit < first_inode_ - 1))
        return fail();
    const u64 sector = u64(inode ? g.imap : g.bitmap) * (bytes_ / 512) + bit / 4096;
    u8 bits[512], desc[512];
    const u64 address = u64(first_ + 1) * bytes_ + u64(g.index) * 32;
    if (fetch(sector, bits) != Status::ok || fetch(address / 512, desc) != Status::ok)
        return error_;
    const u8 mask = 1u << (bit % 8);
    auto &byte = bits[bit / 8 % 512];
    if (bool(byte & mask) == allocate)
        return fail();
    if (const auto rc = begin(); rc != Status::ok)
        return rc;
    byte ^= mask;
    if (allocate) {
        --free;
        --total;
    } else {
        ++free;
        ++total;
    }
    if (directory)
        g.directories += allocate ? 1 : -1;
    auto *p = desc + address % 512;
    store16(p + 12, g.blocks);
    store16(p + 14, g.inodes);
    store16(p + 16, g.directories);
    if (put(sector, bits) != Status::ok || put(address / 512, desc) != Status::ok)
        return error_;
    return Status::ok;
}

Result<u32> Disk::allocate_block(u32 hint) {
    auto slot = vacancy(Map::blocks, hint);
    if (!slot)
        return std::unexpected(slot.error());
    const auto rc = change(slot->group, Map::blocks, slot->bit, true);
    if (rc != Status::ok)
        return std::unexpected(rc);
    return slot->group.start + slot->bit;
}

Status Disk::free_block(u32 block) {
    if (block < first_ || block >= blocks_)
        return fail();
    auto g = group((block - first_) / per_group_);
    if (!g)
        return g.error();
    return change(*g, Map::blocks, block - g->start, false);
}

Result<u64> Disk::location(u32 number, bool allocated) {
    if (!valid_inode(number))
        return std::unexpected(Status::missing);
    const auto g = group((number - 1) / per_inode_group_);
    if (!g)
        return std::unexpected(g.error());
    const auto bit = (number - 1) % per_inode_group_;
    if (allocated) {
        u8 bits[512];
        if (fetch(u64(g->imap) * (bytes_ / 512) + bit / 4096, bits) != Status::ok)
            return std::unexpected(error_);
        if (!(bits[bit / 8 % 512] & (1u << (bit % 8))))
            return std::unexpected(Status::missing);
    }
    return u64(g->table) * bytes_ + bit * inode_bytes_;
}

Result<Inode> Disk::create(u16 mode, u32 uid, u32 gid, u32 parent) {
    if (error_ != Status::ok || read_only_)
        return std::unexpected(error_ != Status::ok ? error_ : Status::read_only);
    if (!parent || parent > inodes_)
        return std::unexpected(Status::invalid);
    Inode node;
    node.mode = mode;
    if (!node.regular() && !node.directory() && !node.symlink())
        return std::unexpected(Status::unsupported);
    auto slot = vacancy(Map::inodes, (parent - 1) / per_inode_group_);
    if (!slot)
        return std::unexpected(slot.error());
    node.number = slot->group.index * per_inode_group_ + slot->bit + 1;
    node.generation = slot->generation;
    node.links = 1;
    node.uid = uid;
    node.gid = gid;
    node.atime = node.ctime = node.mtime = now_;
    const auto rc = change(slot->group, Map::inodes, slot->bit, true, node.directory());
    if (rc != Status::ok)
        return std::unexpected(rc);
    if (encode(node, true) != Status::ok)
        return std::unexpected(error_);
    return node;
}
} // namespace services::ext2
