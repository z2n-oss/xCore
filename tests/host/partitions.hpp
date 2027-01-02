#pragma once
#include "../../user/services/block/partitions.hpp"
#include <stdexcept>
#include <vector>

namespace partition_tests {
using namespace virtio;
using namespace virtio::partitions;

inline void expect(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}

// Keep the copy locations fixed even when testing forged header addresses.
// No read may escape the two tables or enter the usable data area.
struct Media {
    static constexpr u64 end = 128, backup = 96;
    static constexpr usize bytes = 128 * sizeof(Entry);
    Master mbr{};
    Header primary{}, secondary{};
    u8 table[bytes]{}, mirror[bytes]{};
    std::vector<u8> workspace;
    int reads{}, fail{};
    bool exhausted{};

    static void seal(Header &h) {
        h.crc = 0;
        h.crc = crc32(reinterpret_cast<u8 *>(&h), 92);
    }

    void publish() {
        primary.table_crc = crc32(table, primary.count * primary.stride);
        seal(primary);
        secondary = primary;
        secondary.entries = backup;
        secondary.location = end;
        secondary.alternate = 1;
        seal(secondary);
        memcpy(mirror, table, bytes);
    }

    void entry(unsigned index, Guid type, u8 id, u64 first, u64 last, u64 attrs = 0) {
        const Entry record{type, {{id}}, first, last, attrs, {}};
        memcpy(table + index * primary.stride, &record, sizeof(record));
    }

    explicit Media(u32 stride = 128) {
        mbr.bytes[450] = 0xee;
        mbr.bytes[454] = 1;
        mbr.bytes[458] = end;
        mbr.bytes[510] = 0x55;
        mbr.bytes[511] = 0xaa;
        memcpy(primary.signature, "EFI PART", 8);
        primary.revision = 0x10000;
        primary.size = 92;
        primary.location = 1;
        primary.alternate = end;
        primary.disk.bytes[0] = 19;
        primary.first = 34;
        primary.last = backup - 1;
        primary.entries = 2;
        primary.count = bytes / stride;
        primary.stride = stride;
        entry(0, {{2}}, 4, 92, 95);
        entry(1, {{1}}, 7, 34, 39);
        entry(primary.count - 1, linux_data, 2, 40, 91);
        publish();
    }

    std::span<u8> scratch(usize size) {
        if (exhausted)
            return {};
        workspace.resize(size);
        return workspace;
    }

    bool read(u64 sector, std::span<u8> dest) {
        if (++reads == fail)
            return false;
        const auto copy = [&](const auto &source) {
            expect(dest.size() == sizeof(source), "wrong partition read length");
            memcpy(dest.data(), &source, sizeof(source));
            return true;
        };
        switch (sector) {
        case 0:
            return copy(mbr);
        case 1:
            return copy(primary);
        case end:
            return copy(secondary);
        case 2:
            return copy(table);
        case backup:
            return copy(mirror);
        default:
            throw std::runtime_error("read outside GPT metadata");
        }
    }

    Result<Range> open(Mode selected = Mode::system) {
        reads = 0;
        return partitions::discover(selected, end + 1, *this);
    }
};

inline void run() {
    expect(crc32(reinterpret_cast<const u8 *>("123456789"), 9) == 0xcbf43926, "CRC-32");
    expect(mode("") == Mode::system && mode("raw") == Mode::raw && !mode("raw x"),
           "explicit raw grant only");
    Media media;
    auto range = media.open();
    expect(range && range->first == 40 && range->count == 52 && !range->read_only,
           "select by type independent of order");
    const Disk physical{.sectors = 129, .flags = block::flush};
    const auto disk = range->bind(physical);
    const auto badge = u32(Badge::block);
    expect(disk && disk->info().args[0] == 52 && disk->first == 40 &&
               disk->check(badge, block::transfer(BlockOp::write, 44, 8), true) == Status::ok &&
               disk->check(badge, block::transfer(BlockOp::read, 45, 8), true) == Status::invalid &&
               disk->check(badge, block::transfer(BlockOp::write, ~u64{}, 1), true) ==
                   Status::invalid &&
               !range->bind(Disk{.sectors = 91}),
           "relative partition limits");
    Media wide(256);
    wide.entry(63, linux_data, 2, 40, 91, 1ull << 60);
    wide.publish();
    const auto ro = wide.open().and_then([&](Range part) { return part.bind(physical); });
    expect(ro && ro->flags == (block::flush | block::read_only),
           "wide record with read-only attribute");
    wide.table[128] = 1;
    wide.publish();
    expect(!wide.open(), "nonzero reserved extension");
    expect(!media.open(Mode::raw), "raw cannot expose a GPT disk");
    media.mbr.bytes[466] = 0x0c;
    expect(!media.open(), "hybrid MBR");
    media.mbr = {};
    expect(!media.open() && !media.open(Mode::raw), "lost protective MBR");
    media.primary = media.secondary = {};
    const auto raw = media.open(Mode::raw);
    expect(!media.open() && raw && raw->count == 129, "no raw fallback");

    for (int i = 1; i <= 5; ++i) {
        Media broken;
        broken.fail = i;
        expect(broken.open() == std::unexpected(Status::fault) && broken.reads == i,
               "stop after failed metadata read");
    }
    media = Media{};
    media.exhausted = true;
    expect(media.open() == std::unexpected(Status::no_memory), "table allocation failure");
    media.exhausted = false;
    ++media.primary.crc;
    expect(!media.open(), "primary CRC");
    media.publish();
    ++media.secondary.crc;
    expect(!media.open(), "secondary CRC");
    media.publish();
    ++media.secondary.disk.bytes[0];
    Media::seal(media.secondary);
    expect(!media.open(), "disagreeing disk IDs with valid CRCs");
    media.publish();
    media.secondary.entries = 95;
    Media::seal(media.secondary);
    expect(!media.open(), "backup overlaps usable space");
    media.publish();
    ++media.mirror[5];
    expect(!media.open(), "different partition arrays");
    ++media.table[5];
    expect(!media.open(), "identical arrays with wrong CRC");
    media.primary.entries = ~u64{};
    media.publish();
    expect(!media.open(), "wrapped table bounds");
    media = Media{};
    media.secondary.count = media.primary.count = ~u32{};
    Media::seal(media.primary);
    Media::seal(media.secondary);
    expect(media.open() == std::unexpected(Status::too_large), "unbounded table size");

    media = Media{};
    for (Entry bad : {Entry{linux_data, {{1}}, 92, 95, 0, {}}, Entry{{{3}}, {{7}}, 92, 95, 0, {}},
                      Entry{{{3}}, {}, 92, 95, 0, {}}, Entry{{{3}}, {{1}}, 91, 92, 0, {}},
                      Entry{{{3}}, {{1}}, 92, 96, 0, {}}, Entry{{{3}}, {{1}}, 95, 92, 0, {}}}) {
        memcpy(media.table, &bad, sizeof(bad));
        media.publish();
        expect(!media.open(), "ambiguous root, invalid ID or overlapping extent");
    }
    media = Media{};
    media.entry(0, {}, 0, 0, 0);
    media.entry(1, {}, 0, 0, 0);
    media.publish();
    expect(media.open().has_value(), "root alone needs no ESP or other type");
    media.entry(127, {}, 0, 0, 0);
    media.publish();
    expect(media.open() == std::unexpected(Status::missing), "missing root");
}
} // namespace partition_tests
