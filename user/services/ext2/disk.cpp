#include "disk.hpp"
#include <xc/memory.hpp>
#include <bit>

namespace services::ext2 {
namespace {
constexpr u16 clean = 1;
constexpr u32 sparse_super = 1, large_file = 2, file_type = 2;
constexpr u32 descriptor_bytes = 32;

bool power(u32 value, u32 base) {
    while (value > 1 && value % base == 0)
        value /= base;
    return value == 1;
}

bool marked(const u8 *map, u32 bit) {
    return (map[bit / 8] >> (bit % 8)) & 1;
}

bool bitmap(const u8 *bits, u32 bytes, u32 used, u32 free, bool dirty) {
    // A partial last group has no allocatable padding bits.
    for (u32 i = used; i < bytes * 8; ++i)
        if (!marked(bits, i))
            return false;
    if (dirty)
        return true;
    u32 vacant = 0;
    for (u32 i = 0; i < bytes; i += 8) {
        u64 word;
        memcpy(&word, bits + i, sizeof(word));
        vacant += std::popcount(~word);
    }
    return vacant == free;
}
} // namespace

Status Disk::fail(Status reason) {
    read_only_ = true;
    if (error_ == Status::ok)
        error_ = reason == Status::ok ? Status::bad_image : reason;
    return error_;
}

Status Disk::fetch(u64 sector, void *out, usize count) {
    if (error_ != Status::ok)
        return error_;
    if (sector >= io_.sectors || count > io_.sectors - sector)
        return fail();
    if (count == 1) {
        for (usize i = 0; i < slots; ++i)
            if (tags_[i] == sector + 1) {
                memcpy(out, sectors_[i], fs::sector_size);
                return Status::ok;
            }
    }
    if (const auto rc = io_.read(sector, out, count); rc != Status::ok)
        return fail(rc);
    if (count == 1) {
        const auto slot = victim_++ % slots;
        memcpy(sectors_[slot], out, fs::sector_size);
        tags_[slot] = sector + 1;
    }
    return Status::ok;
}

Status Disk::put(u64 sector, const void *data, usize count) {
    if (error_ != Status::ok)
        return error_;
    if (read_only_ || !dirty_)
        return Status::read_only;
    if (sector >= io_.sectors || count > io_.sectors - sector)
        return fail();
    if (const auto rc = io_.write(sector, data, count); rc != Status::ok)
        return fail(rc);
    // Keep the written sector coherent. Full blocks can replace old
    // indirect tables with file data, which must bypass the page.
    for (usize i = 0; i < slots; ++i) {
        if (tags_[i] && tags_[i] - 1 - sector < count) {
            if (count == 1)
                memcpy(sectors_[i], data, fs::sector_size);
            else
                tags_[i] = 0;
        }
    }
    return Status::ok;
}

Status Disk::barrier() {
    const auto rc = io_.flush();
    return rc == Status::ok ? rc : fail(rc);
}

Status Disk::load(u32 block, void *out) {
    if (block >= blocks_)
        return fail();
    return fetch(u64(block) * (bytes_ / 512), out, bytes_ / 512);
}

Status Disk::store(u32 block, const void *data) {
    if (block >= blocks_)
        return fail();
    return put(u64(block) * (bytes_ / 512), data, bytes_ / 512);
}

Status Disk::mount() {
    if (error_ != Status::unavailable || bytes_)
        return Status::busy;
    error_ = Status::ok;
    u8 super[1024];
    if (fetch(2, super, 2) != Status::ok)
        return error_;
    if (load16(super + 56) != 0xef53)
        return fail();

    // Revision 1, classic pointers and bitmaps. The OS-dependent inode
    // fields specify the Linux disk encoding of the high UID and GID halves.
    const auto shift = load32(super + 24);
    const auto features = load32(super + 100);
    const auto descriptor = load16(super + 254);
    inode_bytes_ = load16(super + 88);
    if (load32(super + 72) || load32(super + 76) != 1 || load32(super + 92) ||
        load32(super + 96) != file_type || !(features & large_file) ||
        (features & ~(sparse_super | large_file)) || shift > 2 || load32(super + 28) != shift ||
        (inode_bytes_ != 128 && inode_bytes_ != 256) ||
        (descriptor && descriptor != descriptor_bytes) || load16(super + 206) ||
        load32(super + 232))
        return fail(Status::unsupported);
    bytes_ = 1024u << shift;
    sparse_ = features & sparse_super;
    inodes_ = load32(super);
    blocks_ = load32(super + 4);
    free_blocks_ = load32(super + 12);
    free_inodes_ = load32(super + 16);
    first_ = load32(super + 20);
    per_group_ = load32(super + 32);
    per_inode_group_ = load32(super + 40);
    first_inode_ = load32(super + 84);
    const auto state = load16(super + 58);
    if (first_ != (bytes_ == 1024) || blocks_ <= first_ ||
        u64(blocks_) * (bytes_ / 512) > io_.sectors || !per_group_ || per_group_ > bytes_ * 8 ||
        per_group_ % 8 || load32(super + 36) != per_group_ || per_inode_group_ > bytes_ * 8 ||
        per_inode_group_ % 8 || per_inode_group_ % (bytes_ / inode_bytes_) || first_inode_ < 11 ||
        first_inode_ > per_inode_group_ || load16(super + 90) || (state & ~3u))
        return fail();
    groups_ = 1 + (blocks_ - first_ - 1) / per_group_;
    if (u64(groups_) * per_inode_group_ != inodes_ || free_inodes_ > inodes_ ||
        free_blocks_ > blocks_ || load32(super + 8) > blocks_)
        return fail();
    table_size_ = per_inode_group_ / (bytes_ / inode_bytes_);
    descriptors_ = 1 + (groups_ - 1) / (bytes_ / descriptor_bytes);
    if (u64(descriptors_) + table_size_ + 3 > per_group_)
        return fail();

    serial_ = (u64(load32(super + 104)) << 32) | load32(super + 108);
    now_ = load32(super + 48);
    dirty_ = state != clean;
    if (verify() != Status::ok)
        return error_;
    const auto root = inode(root_inode);
    if (!root)
        return fail(root.error() == Status::unsupported ? Status::unsupported : Status::bad_image);
    if (!root->directory() || !root->size || root->links < 2)
        return fail();
    const auto head = lookup(*root, 0);
    if (!head || !head->block)
        return fail();
    read_only_ = dirty_ || io_.read_only;
    return Status::ok;
}

void Disk::set_time(i64 seconds) {
    if (seconds >= 0)
        now_ = u32(min(u64(seconds), INT32_MAX));
}

Status Disk::begin() {
    if (error_ != Status::ok)
        return error_;
    if (read_only_)
        return Status::read_only;
    if (dirty_)
        return Status::ok;
    u8 super[512];
    if (fetch(2, super) != Status::ok)
        return error_;
    store16(super + 58, 0);
    dirty_ = true;
    if (put(2, super) != Status::ok)
        return error_;
    return barrier();
}

Status Disk::sync() {
    if (error_ != Status::ok)
        return error_;
    if (read_only_)
        return Status::read_only;
    if (!dirty_)
        return Status::ok;

    // Group descriptors and data must be durable before the primary
    // superblock advertises a complete checkpoint and current totals.
    u8 super[512];
    if (barrier() != Status::ok || fetch(2, super) != Status::ok)
        return error_;
    store32(super + 12, free_blocks_);
    store32(super + 16, free_inodes_);
    store32(super + 48, now_);
    store16(super + 58, clean);
    if (put(2, super) != Status::ok || barrier() != Status::ok)
        return error_;
    dirty_ = false;
    return Status::ok;
}

Result<Disk::Group> Disk::group(u32 index) {
    if (index >= groups_)
        return std::unexpected(fail());
    u8 sector[512];
    const u64 address = u64(first_ + 1) * bytes_ + u64(index) * descriptor_bytes;
    if (fetch(address / 512, sector) != Status::ok)
        return std::unexpected(error_);
    const auto *record = sector + address % 512;
    const auto start = first_ + index * per_group_;
    const auto count = u32(min(per_group_, blocks_ - start));
    const bool backup = !sparse_ || !index || power(index, 3) || power(index, 5) || power(index, 7);
    Group g{index,
            start,
            count,
            backup ? 1 + descriptors_ : 0,
            load32(record),
            load32(record + 4),
            load32(record + 8),
            load16(record + 12),
            load16(record + 14),
            load16(record + 16)};
    const auto inside = [&](u32 n) {
        return n >= start && n - start >= g.reserved && n - start < count;
    };
    const auto table = [&](u32 n) { return n >= g.table && n - g.table < table_size_; };
    if (!inside(g.bitmap) || !inside(g.imap) || !inside(g.table) ||
        table_size_ > count - (g.table - start) || g.bitmap == g.imap || table(g.bitmap) ||
        table(g.imap) || g.blocks > count || g.inodes > per_inode_group_ ||
        g.directories > per_inode_group_ - g.inodes || (load16(record + 18) & ~4u))
        return std::unexpected(fail());
    return g;
}

bool Disk::metadata(const Group &g, u32 block) const {
    return block - g.start < g.reserved || block == g.bitmap || block == g.imap ||
           (block >= g.table && block - g.table < table_size_);
}

Status Disk::verify() {
    u64 blocks = 0, inodes = 0;
    u8 map[page_size];
    for (u32 i = 0; i < groups_; ++i) {
        auto g = group(i);
        if (!g || load(g->bitmap, map) != Status::ok)
            return error_;
        if (!bitmap(map, bytes_, g->count, g->blocks, dirty_) ||
            !marked(map, g->bitmap - g->start) || !marked(map, g->imap - g->start))
            return fail();
        for (u32 bit = 0; bit < g->reserved; ++bit)
            if (!marked(map, bit))
                return fail();
        for (u32 bit = 0; bit < table_size_; ++bit)
            if (!marked(map, g->table - g->start + bit))
                return fail();
        if (load(g->imap, map) != Status::ok)
            return error_;
        if (!bitmap(map, bytes_, per_inode_group_, g->inodes, dirty_))
            return fail();
        if (!i)
            for (u32 bit = 0; bit < first_inode_ - 1; ++bit)
                if (!marked(map, bit))
                    return fail();
        inodes += g->inodes;
        blocks += g->blocks;
    }
    if (!dirty_ && (blocks != free_blocks_ || inodes != free_inodes_))
        return fail();
    return Status::ok;
}

Status Disk::data_block(u32 block) {
    if (block < first_ || block >= blocks_)
        return fail();
    const auto g = group((block - first_) / per_group_);
    if (!g || metadata(*g, block))
        return fail();
    const u32 bit = block - g->start;
    u8 sector[512];
    if (fetch(u64(g->bitmap) * (bytes_ / 512) + bit / 4096, sector) != Status::ok)
        return error_;
    return marked(sector, bit % 4096) ? Status::ok : fail();
}
} // namespace services::ext2
