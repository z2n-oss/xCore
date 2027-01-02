#include "directory.hpp"
#include <xc/calendar.hpp>
#include <xc/memory.hpp>

namespace services::fat32 {
namespace {
using namespace media;

Status existing(Directory &dir, const char *path, Path &item) {
    const auto rc = dir.resolve(path, item);
    if (rc != Status::ok)
        return rc;
    return item.found ? Status::ok : Status::missing;
}

Status editable(Disk &disk) {
    if (disk.status() != Status::ok)
        return disk.status();
    return disk.read_only() ? Status::read_only : Status::ok;
}

u32 required(const Disk &disk, u32 size) {
    return size ? 1 + (size - 1) / disk.bytes() : 0;
}

Result<Chain> check(Disk &disk, const Record &file, ChainPoint point = {}) {
    auto chain = disk.chain(file.first(), point);
    if (chain && chain->count < required(disk, file.size()))
        return std::unexpected(disk.fail());
    return chain;
}

// Whole sectors go directly between the transport and the request buffer.
// A partial write preserves only sectors that contain initialized bytes.
struct Transfer {
    u8 *out{};
    const u8 *in{};
    u32 initialized{};
};

Status transfer(Disk &disk, ChainPoint &point, u32 first, u32 offset, usize size,
                Transfer operation) {
    if (!size)
        return Status::ok;
    const auto start = disk.skip(first, offset / disk.bytes(), point);
    if (!start)
        return start.error();
    auto cluster = *start;
    Sector scratch;
    while (size) {
        const auto sector = (offset / sector_size) % disk.sectors();
        const auto within = offset % sector_size;
        const auto lba = disk.lba(cluster) + sector;
        const auto request = within ? 0 : min(bulk, size / sector_size);
        auto count = min(request, disk.sectors() - sector);
        while (count < request) {
            const auto next = disk.next(cluster);
            if (!next)
                return next.error();
            if (*next != cluster + 1)
                break;
            cluster = *next;
            count += min(request - count, disk.sectors());
        }
        if (operation.out && cluster != first && !disk.next(cluster))
            return disk.status();
        usize bytes;
        if (count) {
            const auto rc = operation.out
                                ? disk.read(lba, operation.out, count)
                                : disk.write(lba, operation.in ? operation.in : zeros, count);
            if (rc != Status::ok)
                return rc;
            bytes = count * sector_size;
        } else {
            if (operation.out || offset - within < operation.initialized) {
                if (const auto rc = disk.read(lba, scratch); rc != Status::ok)
                    return rc;
            } else {
                memset(scratch, 0, sizeof(scratch));
            }
            bytes = min(size, sector_size - within);
            if (operation.out)
                memcpy(operation.out, scratch + within, bytes);
            else {
                if (operation.in)
                    memcpy(scratch + within, operation.in, bytes);
                else
                    memset(scratch + within, 0, bytes);
                if (const auto rc = disk.write(lba, scratch); rc != Status::ok)
                    return rc;
            }
        }
        if (operation.out)
            operation.out += bytes;
        if (operation.in)
            operation.in += bytes;
        offset += bytes;
        size -= bytes;
        if (size && offset % disk.bytes() == 0) {
            const auto next = disk.next(cluster);
            if (!next)
                return next.error();
            if (!*next)
                return disk.fail();
            cluster = *next;
        }
    }
    point = disk.point((offset - 1) / disk.bytes(), cluster);
    return Status::ok;
}

Status erase_record(Disk &disk, Directory &dir, const Record &record) {
    if (auto chain = check(disk, record); !chain)
        return chain.error();
    if (const auto rc = disk.begin(); rc != Status::ok)
        return rc;
    if (const auto rc = dir.erase(record); rc != Status::ok)
        return rc;
    return disk.release(record.first());
}

Result<usize> read_record(Disk &disk, const Record &file, ChainPoint &point, u64 offset,
                          void *buffer, usize size) {
    if (file.directory())
        return std::unexpected(Status::is_directory);
    if (offset >= file.size())
        return 0;
    const auto count = min(size, file.size() - offset);
    const auto rc =
        transfer(disk, point, file.first(), u32(offset), count, {.out = static_cast<u8 *>(buffer)});
    if (rc != Status::ok)
        return std::unexpected(rc);
    return count;
}

Result<usize> write_record(Disk &disk, Directory &dir, Path &item, ChainPoint &point, u64 offset,
                           Bytes data, Mode mode, u32 timestamp) {
    auto &file = item.record;
    Placement at;
    if (item.found) {
        if (file.directory())
            return std::unexpected(Status::is_directory);
        if (file.read_only())
            return std::unexpected(Status::read_only);
        if (!data.size && mode != Mode::replace)
            return 0;
    } else {
        file = {};
        if (const auto rc = dir.plan(item, at); rc != Status::ok)
            return std::unexpected(rc);
    }
    const u32 initialized = mode == Mode::replace ? 0 : file.size();
    if (mode != Mode::at)
        offset = initialized;
    if (offset > UINT32_MAX || data.size > UINT32_MAX - offset)
        return std::unexpected(Status::too_large);
    const auto size = u32(data.size ? max(initialized, offset + data.size) : initialized);
    const auto chain = check(disk, file, point);
    if (!chain)
        return std::unexpected(chain.error());
    const auto needed = required(disk, size);
    const auto extra = needed > chain->count ? needed - chain->count : 0;
    if (extra + at.extend > disk.available())
        return std::unexpected(Status::limit);
    if (const auto rc = disk.begin(); rc != Status::ok)
        return std::unexpected(rc);

    auto first = file.first();
    if (extra) {
        const auto allocated = disk.allocate(extra, false);
        if (!allocated)
            return std::unexpected(allocated.error());
        if (!first)
            first = *allocated;
        else if (const auto rc = disk.connect(chain->last, *allocated); rc != Status::ok)
            return std::unexpected(rc);
    }
    if (offset > initialized && data.size) {
        const auto rc = transfer(disk, point, first, initialized, offset - initialized,
                                 {.initialized = initialized});
        if (rc != Status::ok)
            return std::unexpected(rc);
    }
    const auto rc = transfer(disk, point, first, u32(offset), data.size,
                             {.in = data.data, .initialized = u32(max(offset, initialized))});
    if (rc != Status::ok)
        return std::unexpected(rc);

    // Detach excess clusters only after the shortened size is visible.
    file.bytes[11] |= 0x20;
    file.stamp(timestamp, !item.found);
    file.locate(needed ? first : 0, size);
    const auto written = item.found ? dir.update(file) : dir.install(at, file);
    if (written != Status::ok)
        return std::unexpected(written);
    if (needed < chain->count) {
        if (needed) {
            const auto last = disk.skip(first, needed - 1, point);
            if (!last)
                return std::unexpected(last.error());
            const auto rest = disk.next(*last);
            if (!rest)
                return std::unexpected(rest.error());
            if (const auto cut = disk.connect(*last, 0); cut != Status::ok)
                return std::unexpected(cut);
            first = *rest;
        }
        if (const auto released = disk.release(first); released != Status::ok)
            return std::unexpected(released);
    }
    return data.size;
}
} // namespace

void Volume::set_time(i64 seconds) {
    const auto date = calendar::split(seconds);
    if (date.year < 1980 || date.year > 2107)
        return;
    const u32 day = (u32(date.year - 1980) << 9) | (date.month << 5) | date.day;
    timestamp_ = (day << 16) | (date.hour << 11) | (date.minute << 5) | (date.second / 2);
}

Result<Entry> Volume::inspect(const char *path) {
    Directory dir(disk_);
    Path item;
    if (const auto rc = existing(dir, path, item); rc != Status::ok)
        return std::unexpected(rc);
    return item.record.entry(disk_.read_only());
}

Result<Entry> Volume::next(const char *path, u64 &cursor) {
    Directory dir(disk_);
    Path item;
    if (const auto rc = existing(dir, path, item); rc != Status::ok)
        return std::unexpected(rc);
    if (!item.record.directory())
        return std::unexpected(Status::not_directory);
    if (cursor > max_slots)
        return std::unexpected(Status::invalid);
    auto position = u32(cursor);
    Record record;
    const auto rc = dir.next(item.record.first(), position, record);
    if (rc == Status::missing) {
        cursor = 0;
        return Entry{};
    }
    if (rc != Status::ok)
        return std::unexpected(rc);
    cursor = position;
    return record.entry(disk_.read_only());
}

Status Volume::create(const char *path, bool directory, bool hidden) {
    if (const auto rc = editable(disk_); rc != Status::ok)
        return rc;
    Directory dir(disk_);
    Path item;
    if (const auto rc = dir.resolve(path, item); rc != Status::ok)
        return rc;
    if (item.found) {
        if (directory)
            return Status::conflict;
        return item.record.directory() ? Status::is_directory : Status::ok;
    }
    Placement at;
    if (const auto rc = dir.plan(item, at); rc != Status::ok)
        return rc;
    if (at.extend + directory > disk_.available())
        return Status::limit;
    if (const auto rc = disk_.begin(); rc != Status::ok)
        return rc;
    Record record;
    record.bytes[11] = (directory ? 0x10 : 0x20) | (hidden ? 6 : 0);
    record.stamp(timestamp_, true);
    if (directory) {
        const auto first = disk_.allocate(1, true);
        if (!first)
            return first.error();
        if (const auto rc = dir.dots(*first, at.parent, timestamp_); rc != Status::ok)
            return rc;
        record.locate(*first, 0);
    }
    return dir.install(at, record);
}

Status Volume::remove(const char *path, Kind kind) {
    if (const auto rc = editable(disk_); rc != Status::ok)
        return rc;
    Directory dir(disk_);
    Path item;
    if (const auto rc = existing(dir, path, item); rc != Status::ok)
        return rc;
    const auto &record = item.record;
    if (item.root() || record.read_only())
        return Status::read_only;
    if (record.directory()) {
        if (kind == Kind::file)
            return Status::is_directory;
        if (const auto rc = dir.empty(record.first()); rc != Status::ok)
            return rc;
    } else if (kind == Kind::directory) {
        return Status::not_directory;
    }
    return erase_record(disk_, dir, record);
}

Status Volume::rename(const char *from, const char *to, const char *preserve, Moved *out) {
    if (const auto rc = editable(disk_); rc != Status::ok)
        return rc;
    Directory dir(disk_);
    Path source, target;
    if (const auto rc = existing(dir, from, source); rc != Status::ok)
        return rc;
    const auto &old = source.record;
    if (source.root() || old.read_only())
        return Status::read_only;
    if (const auto rc = dir.resolve(to, target, old.directory() ? old.first() : 0);
        rc != Status::ok)
        return rc;
    auto &dest = target.record;
    if (target.root() || (target.found && dest.read_only()))
        return Status::read_only;
    const bool same = target.found && source.parent == target.parent && dest.slot == old.slot;
    if (same && !memcmp(dest.name, target.leaf.text, target.leaf.length + 1)) {
        if (out)
            out->source = old.reference();
        return Status::ok;
    }
    Placement at;
    const bool replace = target.found && !same;
    if (preserve && (!replace || dest.directory()))
        return Status::invalid;
    if (replace) {
        if (old.directory() != dest.directory())
            return old.directory() ? Status::not_directory : Status::is_directory;
        if (dest.directory()) {
            if (const auto rc = dir.empty(dest.first()); rc != Status::ok)
                return rc;
        }
        const auto chain = check(disk_, dest);
        if (!chain)
            return chain.error();
        if (dest.first()) {
            const auto kept = check(disk_, old);
            if (!kept)
                return kept.error();
            if (kept->last == chain->last)
                return disk_.fail();
        }
        if (preserve) {
            Path kept;
            if (const auto rc = dir.resolve(preserve, kept); rc != Status::ok)
                return rc;
            if (kept.found)
                return Status::conflict;
            if (const auto rc = dir.plan(kept, at); rc != Status::ok)
                return rc;
        }
    } else if (const auto rc = dir.plan(target, at); rc != Status::ok) {
        return rc;
    }
    if (at.extend > disk_.available())
        return Status::limit;
    if (const auto rc = disk_.begin(); rc != Status::ok)
        return rc;
    // Publish the new name before retiring the old slots. Any interrupted
    // edit leaves the on-disk dirty marker for an offline consistency check.
    Record moved = old;
    if (replace) {
        if (preserve) {
            Record kept = dest;
            if (const auto rc = dir.install(at, kept); rc != Status::ok)
                return rc;
            if (out)
                out->preserved = kept.reference();
        }
        moved.preceding = dest.preceding;
        moved.parent = dest.parent;
        moved.slot = dest.slot;
        memcpy(moved.bytes, dest.bytes, sizeof(ShortName));
        moved.bytes[12] = dest.bytes[12];
        if (const auto rc = dir.update(moved); rc != Status::ok)
            return rc;
    } else if (const auto rc = dir.install(at, moved); rc != Status::ok)
        return rc;
    if (old.directory() && source.parent != target.parent) {
        if (const auto rc = dir.reparent(old, target.parent); rc != Status::ok)
            return rc;
    }
    if (const auto rc = dir.erase(old); rc != Status::ok)
        return rc;
    if (out)
        out->source = moved.reference();
    return replace && !preserve ? disk_.release(dest.first()) : Status::ok;
}

Result<usize> Volume::read(const char *path, u64 offset, void *buffer, usize size) {
    if (!buffer && size)
        return std::unexpected(Status::invalid);
    Directory dir(disk_);
    Path item;
    if (const auto rc = existing(dir, path, item); rc != Status::ok)
        return std::unexpected(rc);
    ChainPoint point;
    return read_record(disk_, item.record, point, offset, buffer, size);
}

Result<usize> Volume::write(const char *path, u64 offset, Bytes data, Mode mode) {
    if (const auto rc = editable(disk_); rc != Status::ok)
        return std::unexpected(rc);
    if (!data.data && data.size)
        return std::unexpected(Status::invalid);
    Directory dir(disk_);
    Path item;
    if (const auto rc = dir.resolve(path, item); rc != Status::ok)
        return std::unexpected(rc);
    ChainPoint point;
    return write_record(disk_, dir, item, point, offset, data, mode, timestamp_);
}

Status Volume::validate(Reference where) {
    Record file;
    return Directory(disk_).at(where, file);
}

Status Volume::remove(Reference where) {
    if (const auto rc = editable(disk_); rc != Status::ok)
        return rc;
    Directory dir(disk_);
    Record file;
    if (const auto rc = dir.at(where, file); rc != Status::ok)
        return rc;
    return file.read_only() ? Status::read_only : erase_record(disk_, dir, file);
}

Result<usize> Volume::read(Reference where, ChainPoint &point, u64 offset, void *buffer,
                           usize size) {
    if (!buffer && size)
        return std::unexpected(Status::invalid);
    Record file;
    if (const auto rc = Directory(disk_).at(where, file); rc != Status::ok)
        return std::unexpected(rc);
    return read_record(disk_, file, point, offset, buffer, size);
}

Result<usize> Volume::write(Reference &where, ChainPoint &point, u64 offset, Bytes data,
                            Mode mode) {
    if (const auto rc = editable(disk_); rc != Status::ok)
        return std::unexpected(rc);
    if (!data.data && data.size)
        return std::unexpected(Status::invalid);
    Directory dir(disk_);
    Path item;
    if (const auto rc = dir.at(where, item.record); rc != Status::ok)
        return std::unexpected(rc);
    item.found = true;
    auto next = point;
    const auto result = write_record(disk_, dir, item, next, offset, data, mode, timestamp_);
    if (result) {
        where = item.record.reference();
        point = next;
    }
    return result;
}
} // namespace services::fat32
