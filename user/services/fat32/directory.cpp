#include "directory.hpp"
#include <xc/memory.hpp>
#include <xc/text.hpp>

namespace services::fat32::media {
namespace {
constexpr u32 per_sector = sector_size / slot_size;

class Cursor {
    Disk &disk_;
    u32 cluster_{}, sector_{};

  public:
    Sector data;

    explicit Cursor(Disk &disk) : disk_(disk) {}

    Status start(u32 parent, u32 slot) {
        cluster_ = parent;
        sector_ = slot / per_sector;
        while (sector_ >= disk_.sectors()) {
            const auto next = disk_.next(cluster_);
            if (!next)
                return next.error();
            if (!*next)
                return Status::missing;
            cluster_ = *next;
            sector_ -= disk_.sectors();
        }
        return Status::ok;
    }

    Status read() {
        if (sector_ == disk_.sectors()) {
            const auto next = disk_.next(cluster_);
            if (!next)
                return next.error();
            if (!*next)
                return Status::missing;
            cluster_ = *next;
            sector_ = 0;
        }
        return disk_.read(disk_.lba(cluster_) + sector_++, data);
    }

    Status write() { return disk_.write(disk_.lba(cluster_) + sector_ - 1, data); }
};
} // namespace

void Record::locate(u32 first, u32 size) {
    store16(bytes + 20, u16(first >> 16));
    store16(bytes + 26, u16(first));
    store32(bytes + 28, size);
}

void Record::stamp(u32 timestamp, bool created) {
    if (created)
        store32(bytes + 14, timestamp);
    store16(bytes + 18, u16(timestamp >> 16));
    store32(bytes + 22, timestamp);
}

Entry Record::entry(bool volume_read_only) const {
    Entry out{reference(), size(), directory(), volume_read_only || read_only(),
              bool(bytes[11] & 2)};
    copy_string(out.name, sizeof(out.name), name);
    return out;
}

Status Directory::scan(u32 parent, u32 &cursor, Record &record, Component match) {
    Cursor page(disk_);
    if (const auto rc = page.start(parent, cursor); rc != Status::ok)
        return rc;
    LongName long_name;
    while (cursor < max_slots) {
        if (const auto rc = page.read(); rc != Status::ok)
            return rc;
        do {
            const auto *slot = page.data + (cursor++ % per_sector) * slot_size;
            if (!slot[0])
                return Status::missing;
            if (slot[0] != 0xe5 && slot[11] == 0x0f) {
                long_name.consume(slot);
                continue;
            }
            if (slot[0] == 0xe5 || (slot[11] & 8) || slot[0] == '.') {
                long_name.slots = long_name.expected = 0;
                continue;
            }

            char alias[13];
            short_name(slot, alias);
            const auto preceding = long_name.decode(slot, record.name) ? long_name.slots : 0;
            long_name.slots = long_name.expected = 0;
            if (!preceding)
                copy_string(record.name, sizeof(record.name), alias);
            if (match.length && !match.matches(record.name) && !match.matches(alias))
                continue;
            record.parent = parent;
            record.slot = cursor - 1;
            record.preceding = preceding;
            memcpy(record.bytes, slot, slot_size);
            const auto first = record.first();
            if ((record.directory() && record.size()) ||
                (!first && (record.directory() || record.size())) ||
                (first && (first == parent || first == disk_.root())))
                return disk_.fail();
            if (first && !disk_.next(first))
                return disk_.status();
            return Status::ok;
        } while (cursor % per_sector);
    }
    return Status::missing;
}

Status Directory::resolve(const char *path, Path &out, u32 avoid) {
    if (disk_.status() != Status::ok)
        return disk_.status();
    if (!path || *path++ != '/')
        return Status::invalid;
    out.parent = disk_.root();
    if (!*path) {
        out.found = true;
        out.record.bytes[11] = 0x10;
        out.record.locate(out.parent, 0);
        out.record.name[0] = '/';
        return Status::ok;
    }
    for (;;) {
        if (out.parent == avoid)
            return Status::invalid;
        const auto *begin = path;
        while (*path && *path != '/')
            ++path;
        if (*path && !path[1])
            return Status::invalid;
        out.leaf = {begin, usize(path - begin)};
        if (const auto units = out.leaf.encode(); !units)
            return units.error();
        u32 cursor = 0;
        const auto rc = scan(out.parent, cursor, out.record, out.leaf);
        if (!*path && rc == Status::missing) {
            out.found = false;
            return Status::ok;
        }
        if (rc != Status::ok)
            return rc;
        if (!*path) {
            out.found = true;
            return Status::ok;
        }
        if (!out.record.directory())
            return Status::not_directory;
        out.parent = out.record.first();
        ++path;
    }
}

Status Directory::at(Reference where, Record &record) {
    if (!disk_.valid(where.parent) || where.slot >= max_slots || where.preceding > max_long_slots ||
        where.slot < where.preceding)
        return Status::interrupted;
    auto cursor = where.slot - where.preceding;
    const auto rc = scan(where.parent, cursor, record);
    if (rc != Status::ok)
        return rc == Status::missing ? Status::interrupted : rc;
    return !record.directory() && record.reference() == where ? Status::ok : Status::interrupted;
}

Status Directory::empty(u32 first) {
    Record record;
    u32 cursor = 0;
    const auto rc = scan(first, cursor, record);
    if (rc == Status::ok)
        return Status::not_empty;
    return rc == Status::missing ? Status::ok : rc;
}

Status Directory::plan(const Path &path, Placement &out) {
    out.parent = path.parent;
    if (!path.leaf.alias(out.alias)) {
        const auto encoded = path.leaf.encode(out.units);
        if (!encoded)
            return encoded.error();
        out.length = *encoded;
        out.preceding = (*encoded + units_per_slot - 1) / units_per_slot;
    }
    const auto chain = disk_.chain(path.parent);
    if (!chain)
        return chain.error();
    const auto per_cluster = disk_.sectors() * per_sector;
    if (chain->count > max_slots / per_cluster)
        return disk_.fail();
    const auto capacity = chain->count * per_cluster;
    const auto required = out.preceding + 1;
    u32 start = 0;
    Cursor page(disk_);
    if (const auto rc = page.start(path.parent, 0); rc != Status::ok)
        return rc;
    for (u32 slot = 0; slot < capacity && slot - start < required; ++slot) {
        if (slot % per_sector == 0) {
            if (const auto rc = page.read(); rc != Status::ok)
                return rc;
        }
        const auto *entry = page.data + (slot % per_sector) * slot_size;
        const u8 first = entry[0];
        if (!first) {
            out.terminate = start + required < capacity;
            break;
        }
        if (first != 0xe5) {
            start = slot + 1;
            // A malformed imported long-name tail can precede an empty
            // slot. It must never attach to a newly installed short name.
            out.orphan = !out.preceding && entry[11] == 0x0f;
        }
    }
    if (start + required > max_slots)
        return Status::limit;
    out.slot = start + out.preceding;
    if (out.slot >= capacity) {
        out.tail = chain->last;
        out.extend = 1 + (out.slot - capacity) / per_cluster;
    }
    if (out.preceding) {
        // The slot provides a unique starting suffix for locally created
        // entries. Check for aliases imported from another producer.
        for (u32 i = 0; i <= max_slots; ++i) {
            const auto ordinal = (out.slot + i) % (max_slots + 1) + 1;
            if (!path.leaf.alias(out.alias, ordinal))
                return Status::limit;
            Slot raw{};
            memcpy(raw, out.alias, sizeof(out.alias));
            char candidate[13];
            short_name(raw, candidate);
            u32 cursor = 0;
            Record record;
            const auto rc = scan(path.parent, cursor, record, {candidate, length(candidate)});
            if (rc == Status::missing)
                return Status::ok;
            if (rc != Status::ok)
                return rc;
        }
        return Status::limit;
    }
    return Status::ok;
}

Status Directory::store(u32 parent, u32 slot, const void *data, u32 count) {
    Cursor page(disk_);
    if (const auto rc = page.start(parent, slot); rc != Status::ok)
        return rc == Status::missing ? disk_.fail() : rc;
    const auto *p = static_cast<const u8 *>(data);
    while (count) {
        if (const auto rc = page.read(); rc != Status::ok)
            return rc == Status::missing ? disk_.fail() : rc;
        const auto index = slot % per_sector;
        const auto n = min(count, per_sector - index);
        memcpy(page.data + index * slot_size, p, n * slot_size);
        if (const auto rc = page.write(); rc != Status::ok)
            return rc;
        p += n * slot_size;
        slot += n;
        count -= n;
    }
    return Status::ok;
}

Status Directory::install(const Placement &at, Record &record) {
    if (at.extend) {
        const auto first = disk_.allocate(at.extend, true);
        if (!first)
            return first.error();
        if (const auto rc = disk_.connect(at.tail, *first); rc != Status::ok)
            return rc;
    }
    record.parent = at.parent;
    record.slot = at.slot;
    record.preceding = at.preceding;
    memcpy(record.bytes, at.alias, sizeof(at.alias));
    record.bytes[12] = 0;
    const auto sum = checksum(record.bytes);
    Slot entries[max_long_slots + 2]{};
    for (u32 i = 0; i < at.preceding; ++i)
        long_slot(entries[i], at.units, at.length, u8(at.preceding - i), sum);
    const auto prefix = at.preceding + at.orphan;
    if (at.orphan)
        entries[0][0] = 0xe5;
    memcpy(entries[prefix], record.bytes, slot_size);
    return store(at.parent, at.slot - prefix, entries, prefix + 1 + at.terminate);
}

Status Directory::erase(const Record &record) {
    Slot entries[max_long_slots + 1]{};
    for (unsigned i = 0; i <= record.preceding; ++i)
        entries[i][0] = 0xe5;
    return store(record.parent, record.slot - record.preceding, entries, record.preceding + 1);
}

Status Directory::dots(u32 first, u32 parent, u32 timestamp) {
    Record dot;
    dot.bytes[11] = 0x10;
    dot.stamp(timestamp, true);
    Slot entries[2];
    memcpy(dot.bytes, ".          ", 11);
    dot.locate(first, 0);
    memcpy(entries[0], dot.bytes, slot_size);
    dot.bytes[1] = '.';
    dot.locate(parent == disk_.root() ? 0 : parent, 0);
    memcpy(entries[1], dot.bytes, slot_size);
    return store(first, 0, entries, 2);
}

Status Directory::reparent(const Record &directory, u32 parent) {
    Sector block;
    const auto lba = disk_.lba(directory.first());
    if (const auto rc = disk_.read(lba, block); rc != Status::ok)
        return rc;
    auto *up = block + slot_size;
    if (memcmp(block, ".          ", 11) || !(block[11] & 0x10) || memcmp(up, "..         ", 11) ||
        !(up[11] & 0x10))
        return disk_.fail();
    const auto first = parent == disk_.root() ? 0 : parent;
    store16(up + 20, u16(first >> 16));
    store16(up + 26, u16(first));
    return disk_.write(lba, block);
}
} // namespace services::fat32::media
