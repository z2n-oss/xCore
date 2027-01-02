#include "services/fat32/volume.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace services::fat32;

void require(bool value, const char *what) {
    if (!value) {
        std::fprintf(stderr, "FAT32 contract failed: %s\n", what);
        std::abort();
    }
}

// An independent sparse disk. Missing data sectors read as nonzero bytes
// to catch stale data exposed by allocation and partial-sector writes.
struct Device {
    static constexpr u32 clusters = 65552;
    static constexpr u32 fat = 32, stride = (clusters + 2 + 127) / 128, data = fat + stride * 2;
    static constexpr u32 clean = 0x08000000;
    using Block = std::array<u8, sector_size>;
    std::map<u32, Block> blocks;
    SectorIO io;
    unsigned writes{}, barriers{}, operations{}, fail_at{};
    bool published{}, bulk{}, fail_read{};

    u8 *block(u32 sector) { return blocks[sector].data(); }

    u8 *link(u32 id, unsigned copy = 0) {
        return block(fat + stride * copy + id / 128) + (id % 128) * 4;
    }

    void set(u32 id, u32 value) {
        for (unsigned copy = 0; copy < 2; ++copy)
            media::store32(link(id, copy), value);
    }

    bool dirty() { return !(media::load32(link(1)) & media::load32(link(1, 1)) & clean); }

    explicit Device(unsigned sectors = 1) : io{this, data + clusters * sectors} {
        auto *boot = block(0);
        media::store16(boot + 11, 512);
        boot[13] = sectors;
        media::store16(boot + 14, fat);
        boot[16] = 2;
        boot[21] = 0xf8;
        media::store32(boot + 32, io.sectors);
        media::store32(boot + 36, stride);
        media::store32(boot + 44, 2);
        media::store16(boot + 48, 1);
        media::store16(boot + 50, 6);
        media::store16(boot + 510, 0xaa55);
        auto *info = block(1);
        media::store32(info, 0x41615252);
        media::store32(info + 484, 0x61417272);
        media::store32(info + 488, UINT32_MAX);
        media::store32(info + 492, UINT32_MAX);
        media::store32(info + 508, 0xaa550000);
        blocks[6] = blocks[0];
        blocks[7] = blocks[1];
        set(0, 0x0ffffff8);
        set(1, 0x0fffffff);
        set(2, 0x0fffffff);
        set(3, 0xa0000000);
        for (unsigned i = 0; i < sectors; ++i)
            blocks[data + i] = {};
    }
};

Bytes bytes(const std::string &s) {
    return {reinterpret_cast<const u8 *>(s.data()), s.size()};
}

void expect(Volume &volume, const char *path, const std::string &content) {
    const auto item = volume.inspect(path);
    require(item && !item->directory && item->size == content.size(), "file length");
    std::string result(content.size() + 7, '!');
    const auto n = volume.read(path, 0, result.data(), result.size());
    require(n && *n == content.size() && result[*n] == '!' && result.compare(0, *n, content) == 0,
            "file bytes and short read");
}

void operations(unsigned sectors) {
    Device device(sectors);
    Volume fs(device.io);
    require(fs.mount() == Status::ok && !fs.dirty() && !fs.read_only(), "clean mount");
    fs.set_time(1704067200);
    require(fs.create("/tmp", true) == Status::ok && fs.create("/other", true) == Status::ok &&
                fs.create("/TMP", true) == Status::conflict,
            "directory creation and case folding");
    require(device.dirty() && device.published && device.barriers == 1, "dirty before first edit");
    const char *name = "/tmp/hello-世界-📚.txt";
    std::string sample(10337, 'x');
    for (usize i = 0; i < sample.size(); ++i)
        sample[i] = char(i);
    require(fs.write(name, 0, bytes(sample)) == sample.size(), "multi-cluster write");
    require(device.bulk, "consecutive data sectors in one transfer");
    const auto ref = fs.inspect(name);
    require(ref && ref->reference.parent == 3 && ref->reference.first > 3, "directory locator");
    Volume interrupted(device.io);
    require(interrupted.mount() == Status::ok && interrupted.read_only() && interrupted.dirty() &&
                interrupted.create("/x") == Status::read_only &&
                interrupted.sync() == Status::read_only,
            "unclean mount cannot edit or bless the disk");
    const auto middle = sample.substr(53, 6701);
    std::string slice(middle.size(), '!');
    require(fs.read(name, 53, slice.data(), slice.size()) == slice.size() && slice == middle,
            "unaligned read across clusters");
    require(fs.write(name, 413, bytes("XYZ")) == 3, "in-place write");
    sample.replace(413, 3, "XYZ");
    expect(fs, name, sample);
    require(fs.write(name, 99, bytes("short"), Mode::replace) == 5, "truncate and release tail");
    require(fs.write("/other/B", 0, bytes("foreign")) == 7, "intervening allocation");
    require(fs.write(name, 9031, bytes("end")) == 3 &&
                fs.write(name, 0, bytes("!"), Mode::append) == 1,
            "sparse write and append");
    sample = "short";
    sample.resize(9031);
    sample += "end!";
    expect(fs, name, sample);
    require(fs.write(name, UINT32_MAX, bytes("z")) == std::unexpected(Status::too_large),
            "FAT size limit");

    const char *moved = "/other/Nested";
    require(fs.create("/tmp/sub", true) == Status::ok &&
                fs.rename("/tmp", "/tmp/sub/loop") == Status::invalid &&
                fs.rename("/tmp/sub", moved) == Status::ok,
            "directory move and ancestry");
    require(fs.rename(name, "/other/Nested/readme") == Status::ok &&
                fs.rename("/other/Nested/readme", "/other/B") == Status::ok &&
                fs.remove("/other", Kind::directory) == Status::not_empty,
            "rename replaces file");
    expect(fs, "/other/B", sample);
    require(fs.remove(moved, Kind::directory) == Status::ok &&
                fs.remove("/tmp", Kind::directory) == Status::ok,
            "empty directory removal");
    require(fs.create("/other/B/file") == Status::not_directory &&
                fs.remove("/other") == Status::is_directory &&
                fs.remove("/other/B", Kind::directory) == Status::not_directory &&
                fs.remove("/", Kind::any) == Status::read_only,
            "operation types");

    require(fs.sync() == Status::ok && !device.dirty() && !fs.dirty() && device.barriers == 3,
            "data barrier before clean checkpoint");
    require(device.blocks[1] == device.blocks[7], "FSInfo backup");
    for (u32 s = 0; s < Device::stride; ++s)
        require(device.blocks[Device::fat + s] == device.blocks[Device::fat + Device::stride + s],
                "mirror equality");
    require(media::load32(device.link(3)) == 0xa0000000, "preserve reserved nibble");
    Volume restart(device.io);
    require(restart.mount() == Status::ok && !restart.read_only(), "durable remount");
    expect(restart, "/OTHER/b", sample);
    require(restart.write("/other/B", 0, {}, Mode::replace) == 0 &&
                restart.remove("/other/B") == Status::ok &&
                restart.remove("/other", Kind::directory) == Status::ok &&
                restart.sync() == Status::ok,
            "retire all children");
    require(media::load32(device.block(1) + 488) == Device::clusters - 1 &&
                media::load32(device.block(1) + 492) == 3,
            "free count and allocation hint");
}

void names() {
    Device device;
    Volume fs(device.io);
    require(fs.mount() == Status::ok, "name mount");
    std::vector<std::string> names{"EXACT.TXT", "exactly13char", "123456789012🦊.txt", "a b.x y"};
    names.emplace_back(255, 'n');
    for (unsigned i = 0; i < 30; ++i)
        names.emplace_back("filename with spaces and suffix " + std::to_string(i));
    for (const auto &name : names)
        require(fs.create(("/" + name).c_str()) == Status::ok, "long name and directory expansion");
    u64 cursor{};
    for (const auto &name : names) {
        const auto entry = fs.next("/", cursor);
        require(entry && name == entry->name && cursor, "enumerate complete UTF-8 name");
    }
    const auto end = fs.next("/", cursor);
    require(end && !cursor && !end->name[0], "end of listing");
    require(fs.create(("/" + std::string(256, 'x')).c_str()) == Status::too_large, "LFN bound");
    for (const auto *name : {"", "outside", "/..", "/a/", "/x.", "/x ", "/a:b", "/a?b",
                             "/bad\xc1\x80", "/\xed\xa0\x80", "/bad\xf4\x90\x80\x80"})
        require(fs.create(name) == Status::invalid, "invalid path or Unicode scalar");
    require(fs.rename("/EXACT.TXT", "/Exact.txt") == Status::ok && fs.inspect("/exact.txt") &&
                fs.remove("/eXAct.TxT") == Status::ok,
            "case-only rename");
    for (usize i = 1; i < names.size(); ++i)
        require(fs.remove(("/" + names[i]).c_str()) == Status::ok, "retire LFN slots");
    require(fs.create("/AFTER") == Status::ok, "republish name");
    const auto reused = fs.inspect("/after");
    require(reused && reused->reference.slot == 0, "reuse deleted run");
}

void validation() {
    for (unsigned test = 0; test < 7; ++test) {
        Device device;
        switch (test) {
        case 0:
            device.block(0)[510] = 0;
            break;
        case 1:
            device.io.sectors--;
            break;
        case 2:
            device.block(1)[0] = 0;
            break;
        case 3:
            device.set(2, 3);
            device.set(3, 2);
            break;
        case 4:
            media::store32(device.link(32000, 1), 0x0fffffff);
            break;
        case 5:
            device.block(6)[13] = 2;
            break;
        case 6:
            device.block(0)[13] = 0;
            break;
        }
        Volume fs(device.io);
        require(fs.mount() == Status::bad_image && !device.writes, "reject malformed volume");
    }
    Device full;
    for (u32 id = 3; id < Device::clusters + 2; ++id)
        full.set(id, 0x0fffffff);
    Volume fs(full.io);
    require(fs.mount() == Status::ok &&
                fs.write("/none", 0, bytes("x")) == std::unexpected(Status::limit) &&
                !fs.inspect("/none") && !full.writes,
            "out of space before mutation");
    full.set(65536, 0);
    Volume high(full.io);
    require(high.mount() == Status::ok && high.write("/HIGH", 0, bytes("last")) == 4,
            "consume last free cluster");
    const auto last = high.inspect("/high");
    require(last && last->reference.first == 65536 && high.sync() == Status::ok &&
                media::load32(full.block(1) + 488) == 0 &&
                media::load32(full.block(1) + 492) == UINT32_MAX,
            "high cluster word and full table");
    expect(high, "/high", "last");

    Device locked;
    locked.io.read_only = true;
    Volume ro(locked.io);
    require(ro.mount() == Status::ok && ro.create("/a") == Status::read_only && !locked.writes,
            "transport write protection");
}

void imported() {
    Device device;
    Volume fs(device.io);
    require(fs.mount() == Status::ok && fs.create("/short.txt") == Status::ok &&
                fs.sync() == Status::ok,
            "prepare imported name");
    auto *slots = device.block(Device::data);
    // An orphaned long entry must not name the following short entry.
    slots[13] ^= 1;
    slots[32 + 11] |= 1;
    Volume recovery(device.io);
    u64 cursor{};
    require(recovery.mount() == Status::ok && !recovery.inspect("/short.txt"),
            "bad checksum hides orphan LFN");
    const auto entry = recovery.next("/", cursor);
    require(entry && entry->name[0] && entry->read_only && cursor == 2, "short name fallback");
    const std::string path = std::string("/") + entry->name;
    require(recovery.remove(path.c_str()) == Status::read_only &&
                recovery.write(path.c_str(), 0, bytes("x")) == std::unexpected(Status::read_only),
            "honor file read-only attribute");

    Device invalid;
    auto *file = invalid.block(Device::data);
    std::memcpy(file, "STALE      ", 11);
    media::store16(file + 26, 3);
    media::store32(file + 28, 8);
    Volume stale(invalid.io);
    char byte{};
    require(stale.mount() == Status::ok &&
                stale.read("/STALE", 0, &byte, 1) == std::unexpected(Status::bad_image) && !byte &&
                !invalid.writes,
            "never expose an unallocated cluster");
}

void interruption() {
    Device lost;
    Volume offline(lost.io);
    require(offline.mount() == Status::ok && offline.create("/pending") == Status::ok,
            "pending directory edit");
    lost.fail_read = true;
    require(offline.inspect("/pending") == std::unexpected(Status::unavailable) &&
                offline.sync() == Status::unavailable && offline.read_only() && lost.dirty(),
            "read failure cannot publish a clean checkpoint");
    unsigned last{};
    for (unsigned cut = 0; cut <= last; ++cut) {
        Device device;
        Volume fs(device.io);
        require(fs.mount() == Status::ok, "failure mount");
        device.fail_at = cut;
        auto result = fs.write("/first", 0, bytes("state"));
        const auto rc = result ? fs.sync() : result.error();
        if (!cut) {
            require(rc == Status::ok, "uninterrupted reference");
            last = device.operations;
            continue;
        }
        const auto issued = device.operations;
        require(rc == Status::unavailable && fs.read_only() && fs.sync() == Status::unavailable &&
                    fs.create("/forbidden") == Status::unavailable && issued == device.operations,
                "latch first failed operation");
        Volume recovered(device.io);
        const auto mounted = recovered.mount();
        if (cut == 1)
            require(mounted == Status::ok && !recovered.read_only() && !recovered.inspect("/first"),
                    "no edit when first marker write fails");
        else
            require(mounted == Status::bad_image ||
                        (mounted == Status::ok && recovered.read_only()),
                    "incomplete edit cannot remount writable");
    }
}
} // namespace

namespace services::fat32 {
Status SectorIO::read(u64 lba, void *buffer, usize count) {
    auto &device = *static_cast<Device *>(context);
    require(count && count <= media::bulk && lba + count <= sectors, "bounded read");
    if (device.fail_read)
        return Status::unavailable;
    auto *out = static_cast<u8 *>(buffer);
    for (usize i = 0; i < count; ++i) {
        const auto found = device.blocks.find(lba + i);
        if (found == device.blocks.end())
            std::memset(out, lba + i >= Device::data ? 0xcc : 0, sector_size);
        else
            std::memcpy(out, found->second.data(), sector_size);
        out += sector_size;
    }
    return Status::ok;
}

Status SectorIO::write(u64 lba, const void *buffer, usize count) {
    auto &device = *static_cast<Device *>(context);
    require(!read_only && count && count <= media::bulk && lba + count <= sectors, "bounded write");
    if (++device.operations == device.fail_at)
        return Status::unavailable;
    if (lba != Device::fat && lba != Device::fat + Device::stride)
        require(device.published, "mutation before dirty marker flush");
    device.bulk |= count > 1;
    const auto *in = static_cast<const u8 *>(buffer);
    for (usize i = 0; i < count; ++i)
        std::memcpy(device.block(lba + i), in + i * sector_size, sector_size);
    ++device.writes;
    return Status::ok;
}

Status SectorIO::flush() {
    auto &device = *static_cast<Device *>(context);
    if (++device.operations == device.fail_at)
        return Status::unavailable;
    ++device.barriers;
    device.published = device.dirty();
    return Status::ok;
}
} // namespace services::fat32

int main() {
    operations(1);
    operations(8);
    names();
    validation();
    imported();
    interruption();
    std::puts("FAT32 volume, UTF-8 names, mirror and checkpoint checks passed");
}
