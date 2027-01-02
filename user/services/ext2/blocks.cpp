#include "disk.hpp"
#include <xc/memory.hpp>

namespace services::ext2 {
namespace {
struct Path {
    u32 slot{}, depth{}, digits[3]{};
};

Path path(u64 index, u32 fanout) {
    if (index < 12)
        return {u32(index)};
    index -= 12;
    Path p{12, 1};
    for (u64 span = fanout; index >= span; span *= fanout) {
        index -= span;
        ++p.depth;
        ++p.slot;
    }
    for (unsigned i = p.depth; i; index /= fanout)
        p.digits[--i] = u32(index % fanout);
    return p;
}
} // namespace

// Reads, reservation checks and allocation follow exactly the same path.
// Only the mutation phase may fill missing links. The caller has already
// bounded the index by the capacity of the classic ext2 block map.
Result<Disk::Mapping> Disk::lookup(const Inode &node, u64 index, bool initial, Inode *grow) {
    const auto p = path(index, bytes_ / 4);
    const auto unit = bytes_ / 512;
    auto block = node.blocks[p.slot];
    u32 ancestors[3];
    u8 entry[512];
    u64 sector = 0;
    u32 offset = 0;
    for (unsigned level = 0;; ++level) {
        const auto leaf = level == p.depth;
        const bool fresh = !block;
        if (fresh && !grow) {
            // Sequential preflight counts each absent interior block only
            // on the first request or the first leaf of its subtree.
            u32 missing = 1;
            bool boundary = true;
            for (unsigned i = p.depth; i > level;) {
                boundary &= p.digits[--i] == 0;
                if (initial || boundary)
                    ++missing;
            }
            return Mapping{0, missing};
        }
        if (fresh) {
            // Follow the containing indirect block when growth has moved
            // beyond the inode's original group.
            const auto hint = level ? (ancestors[level - 1] - first_) / per_group_
                                    : (node.number - 1) / per_inode_group_;
            const auto next = allocate_block(hint);
            if (!next)
                return std::unexpected(fail(next.error()));
            block = *next;
            grow->sectors += unit;
            if (!leaf) {
                u8 empty[page_size]{};
                if (store(block, empty) != Status::ok)
                    return std::unexpected(error_);
            }
            if (!level) {
                grow->blocks[p.slot] = block;
            } else {
                store32(entry + offset, block);
                if (put(sector, entry) != Status::ok)
                    return std::unexpected(error_);
            }
        } else {
            for (unsigned i = 0; i < level; ++i)
                if (block == ancestors[i])
                    return std::unexpected(fail());
            if (node.sectors < (level + 1) * unit || data_block(block) != Status::ok)
                return std::unexpected(fail());
        }
        if (leaf)
            return Mapping{block, 0, fresh};
        ancestors[level] = block;
        sector = u64(block) * unit + p.digits[level] / 128;
        offset = p.digits[level] % 128 * 4;
        if (fetch(sector, entry) != Status::ok)
            return std::unexpected(error_);
        block = load32(entry + offset);
    }
}

Result<usize> Disk::read(const Inode &node, u64 offset, void *out, usize count) {
    if (!out && count)
        return std::unexpected(Status::invalid);
    if (const auto rc = live(node); rc != Status::ok)
        return std::unexpected(rc);
    if (offset >= node.size || !count)
        return 0;
    count = min(count, node.size - offset);
    if (node.symlink() && !node.sectors) {
        memcpy(out, reinterpret_cast<const u8 *>(node.blocks) + offset, count);
        return count;
    }
    for (usize done = 0; done < count;) {
        const auto in_block = offset % bytes_;
        const auto n = min(count - done, bytes_ - in_block);
        const auto pos = lookup(node, offset / bytes_);
        if (!pos)
            return std::unexpected(pos.error());
        auto *target = static_cast<u8 *>(out) + done;
        if (!pos->block) {
            if (!node.regular())
                return std::unexpected(fail());
            memset(target, 0, n);
        } else if (n == bytes_) {
            if (load(pos->block, target) != Status::ok)
                return std::unexpected(error_);
        } else {
            u8 scratch[page_size];
            if (load(pos->block, scratch) != Status::ok)
                return std::unexpected(error_);
            memcpy(target, scratch + in_block, n);
        }
        offset += n;
        done += n;
    }
    return count;
}

Status Disk::clear_tail(const Inode &node, u64 end) {
    const auto offset = end % bytes_;
    if (!offset)
        return Status::ok;
    const auto pos = lookup(node, end / bytes_);
    if (!pos)
        return pos.error();
    if (!pos->block)
        return Status::ok;
    u8 data[page_size];
    if (load(pos->block, data) != Status::ok)
        return error_;
    memset(data + offset, 0, bytes_ - offset);
    return store(pos->block, data);
}

Result<usize> Disk::write(Inode &node, u64 offset, Bytes data) {
    if (!data.data && data.size)
        return std::unexpected(Status::invalid);
    if (const auto rc = live(node); rc != Status::ok)
        return std::unexpected(rc);
    if (read_only_)
        return std::unexpected(Status::read_only);
    if (!data.size)
        return 0;
    if (data.size > UINT64_MAX - offset)
        return std::unexpected(Status::too_large);
    const auto end = offset + data.size;
    if (const auto rc = valid_size(node, end); rc != Status::ok)
        return std::unexpected(rc);
    if ((node.directory() && (offset > node.size || offset % bytes_)) ||
        (node.symlink() && (node.size || offset)))
        return std::unexpected(Status::invalid);
    const bool small_link = node.symlink() && end < sizeof(node.blocks);
    if (!small_link) {
        u64 needed = 0;
        for (auto i = offset / bytes_; i <= (end - 1) / bytes_; ++i) {
            const auto pos = lookup(node, i, i == offset / bytes_);
            if (!pos)
                return std::unexpected(pos.error());
            if (!pos->block && node.directory() && i * bytes_ < node.size)
                return std::unexpected(fail());
            needed += pos->missing;
            if (needed > free_blocks_)
                return std::unexpected(Status::limit);
            if (needed > (UINT32_MAX - node.sectors) / (bytes_ / 512))
                return std::unexpected(Status::too_large);
        }
    }
    if (const auto rc = begin(); rc != Status::ok)
        return std::unexpected(rc);
    if (small_link) {
        memcpy(node.blocks, data.data, data.size);
    } else {
        if (offset > node.size && clear_tail(node, node.size) != Status::ok)
            return std::unexpected(error_);
        for (usize done = 0; done < data.size;) {
            const auto in_block = offset % bytes_;
            const auto n = min(data.size - done, bytes_ - in_block);
            const auto pos = lookup(node, offset / bytes_, false, &node);
            if (!pos)
                return std::unexpected(pos.error());
            u8 scratch[page_size];
            const auto *source = data.data + done;
            if (n != bytes_) {
                if (pos->fresh)
                    memset(scratch, 0, bytes_);
                else if (load(pos->block, scratch) != Status::ok)
                    return std::unexpected(error_);
                memcpy(scratch + in_block, source, n);
                source = scratch;
            }
            if (store(pos->block, source) != Status::ok)
                return std::unexpected(error_);
            offset += n;
            done += n;
        }
    }
    node.size = max(node.size, end);
    node.ctime = node.mtime = now_;
    if (encode(node) != Status::ok)
        return std::unexpected(error_);
    return data.size;
}

Status Disk::truncate(Inode &node, u64 size) {
    if (const auto rc = live(node); rc != Status::ok)
        return rc;
    if (read_only_)
        return Status::read_only;
    if (!node.regular())
        return node.directory() ? Status::is_directory : Status::invalid;
    if (const auto rc = valid_size(node, size); rc != Status::ok)
        return rc;
    if (size == node.size)
        return Status::ok;
    if (const auto rc = begin(); rc != Status::ok)
        return rc;
    if (clear_tail(node, min(node.size, size)) != Status::ok)
        return error_;
    if (size < node.size && trim(node, size) != Status::ok)
        return error_;
    node.size = size;
    node.ctime = node.mtime = now_;
    return encode(node);
}

// Visit allocated subtrees only. Depth is fixed by the disk format, so
// trimming a sparse file never walks its logical holes one by one.
Status Disk::trim(Inode &node, u64 size) {
    if (node.symlink() && !node.sectors)
        return Status::ok;
    const auto fanout = bytes_ / 4;
    const auto keep = (size + bytes_ - 1) / bytes_;
    u32 ancestors[3];
    auto prune = [&](this auto &self, u32 &block, u64 start, u64 span, unsigned depth) -> Status {
        if (!block || start + span <= keep)
            return Status::ok;
        for (unsigned i = 0; i < depth; ++i)
            if (block == ancestors[i])
                return fail();
        if (node.sectors < bytes_ / 512 || data_block(block) != Status::ok)
            return fail();
        if (span > 1) {
            ancestors[depth] = block;
            u8 entries[page_size];
            if (load(block, entries) != Status::ok)
                return error_;
            bool left = false, changed = false;
            const auto step = span / fanout;
            for (u32 i = 0; i < fanout; ++i) {
                auto *entry = entries + i * 4;
                auto child = load32(entry);
                if (!child)
                    continue;
                if (self(child, start + step * i, step, depth + 1) != Status::ok)
                    return error_;
                if (child)
                    left = true;
                else {
                    store32(entry, 0);
                    changed = true;
                }
            }
            if (left)
                return changed ? store(block, entries) : Status::ok;
        }
        if (free_block(block) != Status::ok)
            return error_;
        node.sectors -= bytes_ / 512;
        block = 0;
        return Status::ok;
    };
    u64 start = 0, span = 1;
    for (unsigned i = 0; i < 15; ++i) {
        if (i >= 12)
            span *= fanout;
        if (prune(node.blocks[i], start, span, 0) != Status::ok)
            return error_;
        start += span;
    }
    return Status::ok;
}
} // namespace services::ext2
