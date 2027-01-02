#pragma once
#include "queue.hpp"
#include <xc/text.hpp>
#include <bit>
#include <span>

// GPT 1.0 on the 512-byte logical sectors exposed by the virtio transport.
// All media reads finish before publishing the block port.
namespace virtio::partitions {
enum class Mode { system, raw };

constexpr Result<Mode> mode(const char *args) {
    if (!*args)
        return Mode::system;
    if (equal(args, "raw"))
        return Mode::raw;
    return std::unexpected(Status::invalid);
}

struct Guid {
    u8 bytes[16];

    bool operator==(const Guid &) const = default;
};

inline constexpr Guid linux_data{{0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47, 0x8e, 0x79, 0x3d,
                                  0x69, 0xd8, 0x47, 0x7d, 0xe4}};

struct Header {
    u8 signature[8];
    u32 revision, size, crc, reserved;
    u64 location, alternate, first, last;
    Guid disk;
    u64 entries;
    u32 count, stride, table_crc;
    u8 padding[block::sector_bytes - 92];

    bool present() const { return !memcmp(signature, "EFI PART", sizeof(signature)); }
};

struct Entry {
    Guid type, id;
    u64 first, last, attributes;
    u8 name[72];
};

static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Header) == block::sector_bytes && offsetof(Header, padding) == 92);
static_assert(sizeof(Entry) == 128);

inline u32 crc32(const u8 *data, usize size) {
    u32 crc = ~0u;
    for (usize i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

struct Master {
    u8 bytes[block::sector_bytes];

    const u8 *entry(unsigned index) const { return bytes + 446 + index * 16; }

    bool protective() const {
        for (unsigned i = 0; i < 4; ++i)
            if (entry(i)[4] == 0xee)
                return true;
        return false;
    }

    bool valid(u64 end) const {
        if (bytes[510] != 0x55 || bytes[511] != 0xaa)
            return false;
        bool found{};
        for (unsigned i = 0; i < 4; ++i) {
            const auto *record = entry(i);
            constexpr u8 empty[16]{};
            if (!memcmp(record, empty, sizeof(empty)))
                continue;
            u32 start, length;
            memcpy(&start, record + 8, sizeof(start));
            memcpy(&length, record + 12, sizeof(length));
            if (found || record[0] || record[4] != 0xee || start != 1 || length != min(end, ~u32{}))
                return false;
            found = true;
        }
        return found;
    }
};

inline bool valid_header(Header &h, u64 location, u64 alternate) {
    if (!h.present() || h.revision != 0x10000 || h.size != offsetof(Header, padding) ||
        h.reserved || h.location != location || h.alternate != alternate || h.disk == Guid{} ||
        h.last < h.first || h.stride < sizeof(Entry) || !std::has_single_bit(h.stride))
        return false;
    for (auto byte : h.padding)
        if (byte)
            return false;
    const auto expected = h.crc;
    h.crc = 0;
    const auto computed = crc32(reinterpret_cast<const u8 *>(&h), h.size);
    h.crc = expected;
    return computed == expected;
}

// Read the declared arrays only when each lies outside the entire usable
// range and between its own header and the nearest usable sector.
inline Result<usize> table_bytes(Header &a, Header &b, u64 end) {
    if (!valid_header(a, 1, end) || !valid_header(b, end, 1) || a.disk != b.disk ||
        a.first != b.first || a.last != b.last || !a.count || a.count != b.count ||
        a.stride != b.stride || a.table_crc != b.table_crc)
        return std::unexpected(Status::invalid);
    const auto bytes = u64(a.count) * a.stride;
    // Limit untrusted startup metadata, independent of the disk capacity.
    if (bytes > 1024 * 1024)
        return std::unexpected(Status::too_large);
    const auto sectors = align_up(bytes, block::sector_bytes) / block::sector_bytes;
    const auto reserved = max(sectors, 16384 / block::sector_bytes);
    if (a.first < 2 + reserved || a.last >= end || end - a.last <= reserved || a.entries < 2 ||
        a.entries > a.first - sectors || b.entries <= a.last || b.entries > end - sectors)
        return std::unexpected(Status::invalid);
    return bytes;
}

struct Range {
    u64 first, count;
    bool read_only{};

    [[nodiscard]] Result<Disk> bind(Disk disk) const {
        if (!count || first >= disk.sectors || count > disk.sectors - first)
            return std::unexpected(Status::invalid);
        disk.first = first;
        disk.sectors = count;
        if (read_only)
            disk.flags |= block::read_only;
        return disk;
    }
};

// A verified mirror is also workspace for the compact overlap and GUID
// checks. Neither a sector position nor an entry name decides the mount.
inline Result<Range> select(const Header &h, std::span<const u8> primary, std::span<u8> mirror) {
    if (!h.count || h.stride < sizeof(Entry) ||
        reinterpret_cast<usize>(mirror.data()) % alignof(u64) || primary.size() != mirror.size() ||
        primary.size() != u64(h.count) * h.stride ||
        crc32(primary.data(), primary.size()) != h.table_crc ||
        memcmp(primary.data(), mirror.data(), primary.size()))
        return std::unexpected(Status::invalid);

    struct Item {
        Guid id;
        u64 start, end;
    };

    // Freestanding libc++ does not yet expose <algorithm> here. Use an
    // in-place heapsort to bound the worst case for untrusted entry order.
    const auto sort = [](Item *first, Item *last, auto less) {
        auto sift = [&](usize i, usize count) {
            while (2 * i + 1 < count) {
                auto child = 2 * i + 1;
                if (child + 1 < count && less(first[child], first[child + 1]))
                    ++child;
                if (!less(first[i], first[child]))
                    break;
                std::swap(first[i], first[child]);
                i = child;
            }
        };
        const usize count = last - first;
        for (auto i = count / 2; i; --i)
            sift(i - 1, count);
        for (auto n = count; n > 1;) {
            std::swap(first[0], first[--n]);
            sift(0, n);
        }
    };
    static_assert(sizeof(Item) <= sizeof(Entry));
    auto *items = ::new (mirror.data()) Item[h.count];
    auto *tail = items;
    Range selected{};
    for (usize at = 0; at < primary.size(); at += h.stride) {
        Entry entry;
        memcpy(&entry, primary.data() + at, sizeof(entry));
        for (usize i = sizeof(entry); i < h.stride; ++i)
            if (primary[at + i])
                return std::unexpected(Status::invalid);
        if (entry.type == Guid{})
            continue;
        constexpr auto reserved = low_bits(48) & ~u64{7};
        if ((entry.attributes & reserved) || entry.id == Guid{} || entry.first < h.first ||
            entry.last > h.last || entry.first > entry.last)
            return std::unexpected(Status::invalid);
        *tail++ = {entry.id, entry.first, entry.last};
        if (entry.type == linux_data) {
            if (selected.count)
                return std::unexpected(Status::conflict);
            selected = {entry.first, entry.last - entry.first + 1,
                        bool(entry.attributes & (1ull << 60))};
        }
    }
    if (!selected.count)
        return std::unexpected(Status::missing);
    sort(items, tail, [](const Item &a, const Item &b) {
        return memcmp(a.id.bytes, b.id.bytes, sizeof(Guid)) < 0;
    });
    for (auto *it = items + 1; it != tail; ++it)
        if (it[-1].id == it->id)
            return std::unexpected(Status::invalid);
    sort(items, tail, [](const Item &a, const Item &b) { return a.start < b.start; });
    for (auto *it = items + 1; it != tail; ++it)
        if (it->start <= it[-1].end)
            return std::unexpected(Status::invalid);
    return selected;
}

[[nodiscard]] Result<Range> discover(Mode mode, u64 sectors, auto &io) {
    if (sectors < 3)
        return std::unexpected(Status::invalid);
    const auto end = sectors - 1;
    Master mbr;
    Header primary, backup;
    if (!io.read(0, mbr.bytes) ||
        !io.read(1, {reinterpret_cast<u8 *>(&primary), sizeof(primary)}) ||
        !io.read(end, {reinterpret_cast<u8 *>(&backup), sizeof(backup)}))
        return std::unexpected(Status::fault);
    // Raw is an explicit launcher decision. A damaged system disk can
    // never fall back to unpartitioned access after a validation failure.
    if (mode == Mode::raw) {
        if (mbr.protective() || primary.present() || backup.present())
            return std::unexpected(Status::denied);
        return Range{0, sectors};
    }
    if (!mbr.valid(end))
        return std::unexpected(Status::invalid);
    auto size = table_bytes(primary, backup, end);
    if (!size)
        return std::unexpected(size.error());
    const auto padded = align_up(*size, block::sector_bytes);
    auto memory = io.scratch(2 * padded);
    if (memory.size() != 2 * padded)
        return std::unexpected(Status::no_memory);
    auto a = memory.first(padded), b = memory.last(padded);
    if (!io.read(primary.entries, a) || !io.read(backup.entries, b))
        return std::unexpected(Status::fault);
    return select(primary, a.first(*size), b.first(*size));
}
} // namespace virtio::partitions
