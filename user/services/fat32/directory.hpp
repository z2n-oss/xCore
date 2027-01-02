#pragma once
#include "names.hpp"

namespace services::fat32::media {
constexpr u32 slot_size = 32, max_slots = 65536;
using Slot = u8[slot_size];

struct Record {
    u32 parent{}, slot{};
    u8 preceding{};
    Slot bytes{};
    char name[name_size]{};

    bool directory() const { return bytes[11] & 0x10; }

    bool read_only() const { return bytes[11] & 1; }

    u32 size() const { return load32(bytes + 28); }

    u32 first() const { return (u32(load16(bytes + 20)) << 16) | load16(bytes + 26); }

    Reference reference() const {
        return {parent, slot, first(), size(), checksum(bytes), preceding};
    }

    void locate(u32 first, u32 size);
    void stamp(u32 timestamp, bool created);
    Entry entry(bool volume_read_only) const;
};

struct Path {
    u32 parent{};
    Component leaf;
    Record record;
    bool found{};

    bool root() const { return !leaf.length; }
};

// Planning a new name is read-only. All space checks precede the first
// mutation, including directory growth for a long name that crosses clusters.
struct Placement {
    LongUnits units;
    ShortName alias;
    u32 parent{}, slot{}, preceding{}, tail{}, extend{};
    usize length{};
    bool terminate{}, orphan{};
};

class Directory {
    Disk &disk_;
    Status scan(u32 parent, u32 &cursor, Record &record, Component match = {});
    Status store(u32 parent, u32 slot, const void *data, u32 count);

  public:
    explicit Directory(Disk &disk) : disk_(disk) {}

    Status resolve(const char *path, Path &out, u32 avoid = 0);

    Status next(u32 directory, u32 &cursor, Record &record) {
        return scan(directory, cursor, record);
    }

    Status at(Reference where, Record &record);
    Status empty(u32 first);
    Status plan(const Path &path, Placement &out);
    Status install(const Placement &at, Record &record);

    Status update(const Record &record) {
        return store(record.parent, record.slot, record.bytes, 1);
    }

    Status erase(const Record &record);
    Status dots(u32 first, u32 parent, u32 timestamp);
    Status reparent(const Record &directory, u32 parent);
};
} // namespace services::fat32::media
