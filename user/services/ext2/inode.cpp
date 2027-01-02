#include "disk.hpp"
#include <xc/memory.hpp>

namespace services::ext2 {
Status Disk::valid_size(const Inode &node, u64 size) const {
    if (node.symlink())
        return size < bytes_ ? Status::ok : Status::too_large;
    if (node.directory() && (size > UINT32_MAX || size % bytes_))
        return Status::invalid;
    const u64 pointers = bytes_ / 4;
    const auto capacity = 12 + pointers * (1 + pointers * (1 + pointers));
    return size <= capacity * bytes_ ? Status::ok : Status::too_large;
}

Result<Inode> Disk::inode(u32 number) {
    if (error_ != Status::ok)
        return std::unexpected(error_);
    const auto at = location(number, true);
    if (!at)
        return std::unexpected(at.error());
    u8 sector[512];
    if (fetch(*at / 512, sector) != Status::ok)
        return std::unexpected(error_);
    const auto *p = sector + *at % 512;
    Inode node;
    node.number = number;
    node.mode = load16(p);
    node.flags = load32(p + 32);
    if ((!node.regular() && !node.directory() && !node.symlink()) || node.flags ||
        load32(p + 104) || load32(p + 112) || load32(p + 116) ||
        (!node.regular() && load32(p + 108)))
        return std::unexpected(Status::unsupported);
    if (inode_bytes_ == 256) {
        const u32 extra = load16(p + 128);
        if (extra > 128 || extra % 4)
            return std::unexpected(fail());
        if (extra <= 124 && load32(p + 128 + extra) == 0xea020000)
            return std::unexpected(Status::unsupported);
    }

    node.uid = load16(p + 2) | (u32(load16(p + 120)) << 16);
    node.gid = load16(p + 24) | (u32(load16(p + 122)) << 16);
    node.size = load32(p + 4) | (u64(load32(p + 108)) << 32);
    node.atime = load32(p + 8);
    node.ctime = load32(p + 12);
    node.mtime = load32(p + 16);
    node.links = load16(p + 26);
    node.sectors = load32(p + 28);
    node.generation = load32(p + 100);
    const u32 unit = bytes_ / 512;
    if (load32(p + 20) || node.sectors % unit || node.sectors / unit > blocks_ ||
        valid_size(node, node.size) != Status::ok ||
        (node.symlink() && node.sectors != (node.size < sizeof(node.blocks) ? 0 : unit)))
        return std::unexpected(fail());
    if (node.symlink() && !node.sectors)
        memcpy(node.blocks, p + 40, sizeof(node.blocks));
    else
        for (unsigned i = 0; i < 15; ++i)
            node.blocks[i] = load32(p + 40 + 4 * i);
    return node;
}

// Metadata updates may change credentials, timestamps and link counts.
// Only the volume can change block ownership or the file type.
Status Disk::live(const Inode &node) {
    const auto disk = inode(node.number);
    if (!disk)
        return disk.error();
    if (node.generation != disk->generation || ((node.mode ^ disk->mode) & mode_type) ||
        node.flags != disk->flags || node.size != disk->size || node.sectors != disk->sectors ||
        memcmp(node.blocks, disk->blocks, sizeof(node.blocks)))
        return Status::interrupted;
    return Status::ok;
}

Status Disk::encode(const Inode &node, bool fresh) {
    const auto at = location(node.number, false);
    if (!at)
        return fail(at.error());
    u8 sector[512];
    if (fetch(*at / 512, sector) != Status::ok)
        return error_;
    auto *p = sector + *at % 512;
    if (fresh) {
        memset(p, 0, inode_bytes_);
        if (inode_bytes_ == 256) {
            store16(p + 128, 32);
            store32(p + 144, now_);
        }
    }
    store16(p, node.mode);
    store16(p + 2, u16(node.uid));
    store16(p + 120, u16(node.uid >> 16));
    store16(p + 24, u16(node.gid));
    store16(p + 122, u16(node.gid >> 16));
    store32(p + 4, u32(node.size));
    store32(p + 108, u32(node.size >> 32));
    const u32 extra = inode_bytes_ == 256 ? load16(p + 128) : 0;
    auto timestamp = [&](unsigned offset, unsigned extension, u32 stamp) {
        if (extra >= extension + 4 - 128 && load32(p + offset) != stamp)
            store32(p + extension, 0);
        store32(p + offset, stamp);
    };
    timestamp(8, 140, node.atime);
    timestamp(12, 132, node.ctime);
    timestamp(16, 136, node.mtime);
    store16(p + 26, node.links);
    store32(p + 28, node.sectors);
    store32(p + 100, node.generation);
    if (node.symlink() && !node.sectors)
        memcpy(p + 40, node.blocks, sizeof(node.blocks));
    else
        for (unsigned i = 0; i < 15; ++i)
            store32(p + 40 + 4 * i, node.blocks[i]);
    return put(*at / 512, sector);
}

Status Disk::save(const Inode &node) {
    if (const auto rc = live(node); rc != Status::ok)
        return rc;
    if (const auto rc = begin(); rc != Status::ok)
        return rc;
    return encode(node);
}

Status Disk::release(Inode &node) {
    if (node.number < first_inode_ || node.links)
        return Status::invalid;
    if (const auto rc = live(node); rc != Status::ok)
        return rc;
    if (const auto rc = begin(); rc != Status::ok)
        return rc;
    if (trim(node, 0) != Status::ok || node.sectors)
        return fail();
    auto g = group((node.number - 1) / per_inode_group_);
    if (!g)
        return g.error();
    const auto bit = (node.number - 1) % per_inode_group_;
    const u64 at = u64(g->table) * bytes_ + bit * inode_bytes_;
    u8 sector[512];
    if (fetch(at / 512, sector) != Status::ok)
        return error_;
    auto *p = sector + at % 512;
    memset(p, 0, inode_bytes_);
    store32(p + 20, now_ ? now_ : 1);
    store32(p + 100, node.generation);
    if (put(at / 512, sector) != Status::ok)
        return error_;
    if (const auto rc = change(*g, Map::inodes, bit, false, node.directory()); rc != Status::ok)
        return rc;
    node = {};
    return Status::ok;
}
} // namespace services::ext2
