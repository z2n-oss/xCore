#include "disk.hpp"
#include <xc/memory.hpp>

namespace services::fat32::media {
namespace {
constexpr u32 mask = 0x0fffffff, eoc = 0x0ffffff8;
constexpr u32 clean_shutdown = 0x08000000, no_io_errors = 0x04000000;
constexpr u32 flags_mask = clean_shutdown | no_io_errors;
constexpr u32 links_per_sector = sector_size / sizeof(u32);

bool valid_info(const Sector &s) {
    return load32(s) == 0x41615252 && load32(s + 484) == 0x61417272 &&
           load32(s + 508) == 0xaa550000;
}

u8 *cell(Sector &s, u32 cluster) {
    return s + sizeof(u32) * (cluster % links_per_sector);
}

void link(Sector &sector, u32 from, u32 to) {
    auto *entry = cell(sector, from);
    store32(entry, (load32(entry) & ~mask) | to);
}
} // namespace

Status Disk::fail(Status status) {
    revision_ = 0;
    read_only_ = true;
    return error_ = status;
}

Status Disk::read(u32 lba, void *buffer, usize count) {
    if (error_ != Status::ok)
        return error_;
    if (u64(lba) + count > (total_ ? total_ : io_.sectors))
        return fail();
    const auto result = io_.read(lba, buffer, count);
    return result == Status::ok ? result : fail(result);
}

Status Disk::write(u32 lba, const void *buffer, usize count) {
    if (error_ != Status::ok)
        return error_;
    if (read_only_ || !dirty_)
        return Status::read_only;
    if (u64(lba) + count > (total_ ? total_ : io_.sectors))
        return fail();
    const auto result = io_.write(lba, buffer, count);
    return result == Status::ok ? result : fail(result);
}

Status Disk::mount() {
    if (fat_ || error_ != Status::unavailable)
        return Status::busy;
    error_ = Status::ok;
    Sector boot;
    if (read(0, boot) != Status::ok)
        return error_;
    if (load16(boot + 510) != 0xaa55 || load16(boot + 17) || load16(boot + 19) || load16(boot + 22))
        return fail();

    // This driver owns an unpartitioned volume with two mirrored FATs.
    if (load16(boot + 11) != sector_size || boot[16] != 2 || (load16(boot + 40) & 0x80) ||
        load16(boot + 42))
        return fail(Status::unsupported);
    per_cluster_ = boot[13];
    fat_ = load16(boot + 14);
    stride_ = load32(boot + 36);
    root_ = load32(boot + 44);
    serial_ = load32(boot + 67);
    info_ = load16(boot + 48);
    backup_ = load16(boot + 50);
    total_ = load32(boot + 32);
    const u64 data = fat_ + 2 * u64(stride_);
    if (!per_cluster_ || per_cluster_ > 64 || (per_cluster_ & (per_cluster_ - 1)) || !info_ ||
        info_ >= fat_ || data >= total_ || total_ > io_.sectors)
        return fail();
    data_ = u32(data);
    clusters_ = (total_ - data_) / per_cluster_;
    if (clusters_ < 65525 || clusters_ + u64(1) >= 0x0ffffff0 ||
        u64(stride_) * links_per_sector < u64(clusters_) + 2 || !valid(root_))
        return fail();

    Sector info;
    if (read(info_, info) != Status::ok)
        return error_;
    if (!valid_info(info))
        return fail();
    if (backup_ && backup_ != 0xffff) {
        if (backup_ == info_ || backup_ + info_ >= fat_)
            return fail();
        if (read(backup_, info) != Status::ok)
            return error_;
        if (load16(info + 510) != 0xaa55 || memcmp(info + 11, boot + 11, 42))
            return fail();
        if (read(backup_ + info_, info) != Status::ok)
            return error_;
        if (!valid_info(info))
            return fail();
    } else {
        backup_ = 0;
    }
    if (scan(boot[21]) != Status::ok)
        return error_;
    const auto directory = chain(root_);
    return directory ? Status::ok : directory.error();
}

Status Disk::scan(u8 media) {
    // Verify both copies and derive free space from the table. FSInfo
    // counts and hints can be stale even on clean external volumes.
    if (media != 0xf0 && media < 0xf8)
        return fail();
    Sector primary[bulk], mirror[bulk];
    const auto entries = clusters_ + 2;
    const auto sectors = (entries + links_per_sector - 1) / links_per_sector;
    for (u32 start = 0; start < sectors;) {
        const auto count = min(bulk, sectors - start);
        if (read(fat_ + start, primary, count) != Status::ok ||
            read(fat_ + stride_ + start, mirror, count) != Status::ok)
            return error_;

        if (!start) {
            const auto flags = load32(primary[0] + 4);
            const auto copy = load32(mirror[0] + 4);
            if ((load32(primary[0]) & mask) != (0x0fffff00u | media) ||
                (flags & (mask ^ flags_mask)) != (mask ^ flags_mask) ||
                ((flags ^ copy) & ~flags_mask))
                return fail();
            // Interrupted checkpoint publication may have updated only one copy.
            dirty_ = (flags & copy & flags_mask) != flags_mask;
            read_only_ = dirty_ || io_.read_only;
            store32(mirror[0] + 4, flags);
        }
        for (u32 i = 0; i < count; ++i) {
            const auto base = (start + i) * links_per_sector;
            const auto n = min(entries - base, links_per_sector);
            if (memcmp(primary[i], mirror[i], n * sizeof(u32)))
                return fail();
            for (u32 k = 0; k < n; ++k) {
                const auto entry = load32(cell(primary[i], k)) & mask;
                if (entry == 0) {
                    ++free_;
                    if (!hint_)
                        hint_ = base + k;
                } else if (base + k >= 2 && entry < 0x0ffffff7 &&
                           (!valid(entry) || entry == base + k)) {
                    return fail();
                }
            }
        }
        start += count;
    }
    return Status::ok;
}

Status Disk::select(u32 index) {
    if (index == index_)
        return error_;
    if (read(fat_ + index, window_) == Status::ok)
        index_ = index;
    return error_;
}

Status Disk::publish() {
    if (const auto rc = write(fat_ + index_, window_); rc != Status::ok)
        return rc;
    return write(fat_ + stride_ + index_, window_);
}

Status Disk::flags(bool clean) {
    if (select(0) != Status::ok)
        return error_;
    const auto value = load32(window_ + 4);
    store32(window_ + 4, clean ? value | clean_shutdown : value & ~clean_shutdown);
    if (const auto rc = publish(); rc != Status::ok)
        return rc;
    const auto result = io_.flush();
    return result == Status::ok ? result : fail(result);
}

Status Disk::begin() {
    if (error_ != Status::ok)
        return error_;
    if (read_only_)
        return Status::read_only;
    if (dirty_)
        return Status::ok;
    dirty_ = true;
    // No allocation, directory or data write can precede this barrier.
    return flags(false);
}

Status Disk::sync() {
    if (error_ != Status::ok)
        return error_;
    if (read_only_)
        return Status::read_only;
    if (!dirty_)
        return Status::ok;
    Sector info;
    if (read(info_, info) != Status::ok)
        return error_;
    if (free_ && find_free() != Status::ok)
        return error_;
    store32(info + 488, free_);
    store32(info + 492, free_ ? hint_ : UINT32_MAX);
    if (write(info_, info) != Status::ok || (backup_ && write(backup_ + info_, info) != Status::ok))
        return error_;
    if (const auto rc = io_.flush(); rc != Status::ok)
        return fail(rc);
    if (flags(true) != Status::ok) {
        // A failed final barrier leaves durability unknown. Make a best
        // effort to restore both dirty flags, then keep the owner stopped.
        if (index_ == 0) {
            store32(window_ + 4, load32(window_ + 4) & ~flags_mask);
            io_.write(fat_, window_);
            io_.write(fat_ + stride_, window_);
            io_.flush();
        }
        return error_;
    }
    dirty_ = false;
    return Status::ok;
}

Result<u32> Disk::next(u32 cluster) {
    if (!valid(cluster))
        return std::unexpected(fail());
    if (select(cluster / links_per_sector) != Status::ok)
        return std::unexpected(error_);
    const auto link = load32(cell(window_, cluster)) & mask;
    if (link >= eoc)
        return 0;
    if (!valid(link) || link == cluster)
        return std::unexpected(fail());
    return link;
}

Result<u32> Disk::skip(u32 first, u32 count, ChainPoint position) {
    if (count >= clusters_)
        return std::unexpected(fail());
    if (first && current(position) && position.index <= count) {
        first = position.cluster;
        count -= position.index;
    }
    while (count--) {
        const auto link = next(first);
        if (!link)
            return link;
        if (!*link)
            return std::unexpected(fail());
        first = *link;
    }
    return first;
}

Result<Chain> Disk::chain(u32 first, ChainPoint position) {
    Chain chain;
    if (first && current(position)) {
        first = position.cluster;
        chain.count = position.index;
    }
    // Compare against the node at each power of two. Cycles are caught
    // in a single traversal without a bitmap or a second FAT cursor.
    auto anchor = first;
    while (first) {
        chain.last = first;
        if (++chain.count > clusters_)
            return std::unexpected(fail());
        if ((chain.count & (chain.count - 1)) == 0)
            anchor = first;
        const auto link = next(first);
        if (!link)
            return std::unexpected(link.error());
        if (*link == anchor)
            return std::unexpected(fail());
        first = *link;
    }
    return chain;
}

Status Disk::connect(u32 cluster, u32 next) {
    if (!valid(cluster) || (next && !valid(next)))
        return fail();
    if (select(cluster / links_per_sector) != Status::ok)
        return error_;
    if ((load32(cell(window_, cluster)) & mask) < eoc)
        changed();
    link(window_, cluster, next ? next : mask);
    return publish();
}

Status Disk::find_free() {
    for (u32 i = 0; i < clusters_; ++i, ++hint_) {
        if (!valid(hint_))
            hint_ = 2;
        if (select(hint_ / links_per_sector) != Status::ok)
            return error_;
        if (!(load32(cell(window_, hint_)) & mask))
            return Status::ok;
    }
    return fail();
}

Result<u32> Disk::allocate(u32 count, bool clear) {
    if (count > free_)
        return std::unexpected(Status::limit);
    u32 first = 0, last = 0;
    while (count) {
        if (find_free() != Status::ok)
            return std::unexpected(error_);
        // Build one sector's worth of links locally. Publish both copies
        // before attaching this run to the previous tail.
        const auto start = hint_;
        const auto end = min((index_ + 1) * links_per_sector, clusters_ + 2);
        auto tail = start;
        for (; hint_ < end && count; ++hint_) {
            if (load32(cell(window_, hint_)) & mask)
                continue;
            if (clear) {
                for (u32 i = 0; i < per_cluster_;) {
                    const auto n = min(bulk, per_cluster_ - i);
                    if (write(lba(hint_) + i, zeros, n) != Status::ok)
                        return std::unexpected(error_);
                    i += n;
                }
            }
            if (hint_ != start)
                link(window_, tail, hint_);
            tail = hint_;
            --count;
            --free_;
        }
        link(window_, tail, mask);
        if (publish() != Status::ok)
            return std::unexpected(error_);
        if (!first)
            first = start;
        else if (connect(last, start) != Status::ok)
            return std::unexpected(error_);
        last = tail;
    }
    return first;
}

Status Disk::release(u32 first) {
    if (first)
        changed();
    while (first) {
        const auto index = first / links_per_sector;
        do {
            const auto following = next(first);
            if (!following)
                return following.error();
            link(window_, first, 0);
            if (!valid(hint_) || first < hint_)
                hint_ = first;
            ++free_;
            first = *following;
        } while (first && first / links_per_sector == index);
        if (const auto rc = publish(); rc != Status::ok)
            return rc;
    }
    return Status::ok;
}
} // namespace services::fat32::media
