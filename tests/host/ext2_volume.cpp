// Independent disk-format tests use disposable local images and the
// installed e2fsprogs command line. No e2fsprogs code is linked.
#include "services/ext2/directory.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
using namespace services::ext2;
using services::fs::SectorIO;

void require(bool ok, const char *why) {
    if (!ok) {
        std::fprintf(stderr, "ext2: %s\n", why);
        std::exit(1);
    }
}

void run(const std::string &command) {
    require(std::system(command.c_str()) == 0, command.c_str());
}

std::vector<u8> read_file(const std::string &name) {
    std::ifstream file(name, std::ios::binary | std::ios::ate);
    require(bool(file), "open fixture");
    std::vector<u8> bytes(usize(file.tellg()));
    file.seekg(0);
    require(bool(file.read(reinterpret_cast<char *>(bytes.data()), bytes.size())), "read fixture");
    return bytes;
}

struct Device {
    std::vector<u8> bytes;
    SectorIO io;
    unsigned edits{}, cut{};
    bool durable{}, published{};

    explicit Device(const std::vector<u8> &seed) : bytes(seed), io{this, seed.size() / 512} {}

    void bounds(u64 sector, usize count) const {
        require(count && count <= 8 && sector < io.sectors && count <= io.sectors - sector,
                "device bounds");
    }
};

void expect(Disk &disk, const Inode &node, u64 offset, Bytes data) {
    std::vector<u8> out(data.size + 1, 0x6d);
    require(disk.read(node, offset, out.data(), data.size) == data.size &&
                !std::memcmp(out.data(), data.data, data.size) && out.back() == 0x6d,
            "read back bytes");
}

Inode make(Disk &disk, u16 mode = mode_regular) {
    const auto result = disk.create(mode | 0755, 0x23456789, 0x12345678);
    require(bool(result) && result->generation && result->links == 1, "create inode");
    return *result;
}

void drop(Disk &disk, Inode &node) {
    node.links = 0;
    require(disk.release(node) == Status::ok && !node.number, "release inode");
}

void lifetime(Disk &disk) {
    const auto before = disk.free_blocks(), slots = disk.free_inodes();
    const u64 b = disk.block_size(), fanout = b / 4;
    auto node = make(disk);
    const auto old = node;
    drop(disk, node);
    node = make(disk);
    require(node.number == old.number && node.generation == old.generation + 1 &&
                disk.save(old) == Status::interrupted,
            "stale inode generation");
    const u8 contents[] = {61, 20, 5, 82};
    const Bytes bytes{contents, sizeof(contents)};
    // A full block prune updates the same indirect sector previously
    // written by two smaller stores. Re-extending must expose a hole.
    require(disk.write(node, 12 * b, bytes) == 4 && disk.write(node, 13 * b, bytes) == 4 &&
                disk.truncate(node, 13 * b) == Status::ok &&
                disk.truncate(node, 14 * b) == Status::ok,
            "prune and extend within a single indirect table");
    const u8 zero[4]{};
    expect(disk, node, 13 * b, {zero, sizeof(zero)});
    expect(disk, node, 12 * b, bytes);
    require(disk.truncate(node, 0) == Status::ok && disk.free_blocks() == before,
            "retire cached table");
    const u64 edges[] = {12, 12 + fanout, 12 + fanout + fanout * fanout};
    for (auto edge : edges) {
        const u64 end = edge * b + 2;
        require(disk.write(node, end - 4, bytes) == 4, "indirection boundary write");
        expect(disk, node, end - 4, bytes);
        const u8 zero[7]{};
        expect(disk, node, end - 11, {zero, 7});
        require(disk.truncate(node, end - 3) == Status::ok &&
                    disk.truncate(node, end) == Status::ok,
                "sparse shrink and grow");
        const u8 partial[] = {61, 0, 0, 0};
        expect(disk, node, end - 4, {partial, 4});
    }
    require(disk.truncate(node, 0) == Status::ok && !node.sectors && disk.free_blocks() == before,
            "release sparse tree");
    drop(disk, node);
    node = make(disk, mode_directory);
    node.links = 2;
    std::vector<u8> page(b);
    require(disk.write(node, b, {page.data(), b}) == std::unexpected(Status::invalid) &&
                disk.write(node, 0, {page.data(), b}) == b,
            "directory growth without gaps");
    drop(disk, node);
    require(disk.free_blocks() == before && disk.free_inodes() == slots, "group totals restored");
}

void entries(Disk &disk, Inode &root, Inode &file, Inode &sparse, Inode &short_link,
             Inode &long_link) {
    Directory dir(disk);
    require(dir.lookup(root, "lost+found").has_value(), "imported directory record");
    auto child = make(disk, mode_directory);
    child.links = 2;
    ++root.links;
    require(dir.initialize(child, root) == Status::ok &&
                dir.insert(root, "sub", child) == Status::ok &&
                dir.lookup(child, ".") == child.number && dir.lookup(child, "..") == root.number &&
                dir.empty(child) == true &&
                dir.lookup(file, "x") == std::unexpected(Status::not_directory),
            "dot entries and root links");
    require(dir.insert(child, ".", file) == Status::invalid &&
                dir.insert(child, "../file", file) == Status::invalid &&
                dir.erase(child, "..") == Status::invalid &&
                dir.insert(child, std::string(256, 'x').c_str(), file) == Status::too_large,
            "reject invalid names");
    const auto name = [](unsigned i) { return std::string(255, char('a' + i)); };
    for (unsigned i = 0; i < 20; ++i)
        require(dir.insert(child, name(i).c_str(), file) == Status::ok, "grow directory");
    require(child.size > disk.block_size() && dir.empty(child) == false &&
                dir.insert(child, name(19).c_str(), sparse) == Status::conflict &&
                dir.replace(child, name(12).c_str(), sparse) == Status::ok &&
                dir.lookup(child, name(12).c_str()) == sparse.number,
            "replace and reject duplicates");
    u64 cursor = 4;
    require(dir.next(child, cursor) == std::unexpected(Status::invalid), "cursor inside a record");
    cursor = 0;
    for (unsigned i = 0; i < 22; ++i) {
        auto item = dir.next(child, cursor);
        require(item && item->name == (i == 0   ? std::string(".")
                                       : i == 1 ? std::string("..")
                                                : name(i - 2)),
                "ordered directory cursor");
    }
    require(dir.next(child, cursor) == std::unexpected(Status::missing), "end of directory");
    const auto size = child.size;
    for (unsigned i = 0; i < 20; ++i)
        require(dir.erase(child, name(i).c_str()) == Status::ok, "merge directory slots");
    ++file.links;
    require(dir.empty(child) == true && dir.insert(child, "alias", file) == Status::ok &&
                child.size == size && disk.save(file) == Status::ok,
            "reuse space and retain alias");
    auto moved = make(disk, mode_directory);
    ++moved.links;
    ++child.links;
    require(dir.initialize(moved, child) == Status::ok &&
                dir.insert(child, "before", moved) == Status::ok,
            "original parent");
    ++root.links;
    --child.links;
    require(dir.insert(root, "after", moved) == Status::ok &&
                dir.replace(moved, "..", root) == Status::ok &&
                dir.erase(child, "before") == Status::ok && dir.lookup(moved, "..") == root.number,
            "move to another directory");
    require(dir.insert(root, "file", file) == Status::ok &&
                dir.insert(root, "sparse", sparse) == Status::ok &&
                dir.insert(root, "short", short_link) == Status::ok &&
                dir.insert(root, "long", long_link) == Status::ok,
            "persist names");
}

void round_trip(const std::string &image, const std::vector<u8> &seed, unsigned block) {
    Device device(seed);
    Disk disk(device.io);
    require(disk.mount() == Status::ok && disk.block_size() == block && !disk.dirty() &&
                !disk.read_only(),
            "mount profile");
    disk.set_time(i64(disk.now()) + 1);
    auto root = disk.inode(root_inode);
    require(root && root->directory(), "root");
    std::vector<u8> content(block * 16 + 17);
    for (usize i = 0; i < content.size(); ++i)
        content[i] = u8(31 * i + 9);
    lifetime(disk);
    auto file = make(disk);
    require(disk.write(file, 0, {content.data(), content.size()}) == content.size(),
            "direct and single indirect");
    file.mode = mode_regular | 0640;
    require(disk.save(file) == Status::ok, "persist permissions");
    auto sparse = make(disk);
    const u64 fanout = block / 4;
    const u64 high = (12 + fanout + fanout * fanout) * block + 71;
    require(disk.write(sparse, high, {content.data(), 3}) == 3 && sparse.sectors == 4 * block / 512,
            "first triple-indirect leaf");
    auto short_link = make(disk, mode_symlink), long_link = make(disk, mode_symlink);
    const std::string target(60, 'x');
    const auto *name = reinterpret_cast<const u8 *>(target.data());
    require(disk.write(short_link, 0, {name, 59}) == 59 && !short_link.sectors &&
                disk.write(long_link, 0, {name, 60}) == 60 && long_link.sectors == block / 512,
            "inline and external link boundary");
    entries(disk, *root, file, sparse, short_link, long_link);
    require(disk.dirty() && disk.sync() == Status::ok && !disk.dirty(), "clean checkpoint");

    Disk fresh(device.io);
    require(fresh.mount() == Status::ok && fresh.serial() == disk.serial(), "remount");
    const auto reopened = fresh.inode(file.number);
    require(reopened && reopened->uid == file.uid && reopened->gid == file.gid &&
                reopened->generation == file.generation && reopened->mode == file.mode &&
                reopened->links == 2 && reopened->atime == disk.now() &&
                reopened->mtime == disk.now() && reopened->ctime == disk.now(),
            "owner, mode, times, links and generation");
    expect(fresh, *reopened, 0, {content.data(), content.size()});
    expect(fresh, sparse, high, {content.data(), 3});
    expect(fresh, short_link, 0, {name, 59});
    expect(fresh, long_link, 0, {name, 60});
    {
        std::ofstream stream(image, std::ios::binary | std::ios::trunc);
        require(bool(stream.write(reinterpret_cast<const char *>(device.bytes.data()),
                                  device.bytes.size())),
                "export image");
    }
    run("debugfs -R 'dump /sub/alias " + image + ".out' " + image);
    require(read_file(image + ".out") == content, "debugfs file dump");
    run("e2fsck -fn " + image);
}

// Corrupt only private in-memory copies of the 1 KiB, 128-byte fixture.
void rejection(const std::vector<u8> &seed) {
    auto reject = [&](auto edit, Status expected) {
        Device device(seed);
        auto *super = device.bytes.data() + 1024;
        auto *group = super + 1024;
        auto *root = device.bytes.data() + 1024 * load32(group + 8) + 128;
        edit(super, group, root);
        Disk disk(device.io);
        require(disk.mount() == expected && disk.read_only() && !device.edits,
                "reject invalid mount");
    };
    reject([](u8 *s, u8 *, u8 *) { store32(s + 96, 0x42); }, Status::unsupported);
    reject([](u8 *s, u8 *, u8 *) { store32(s + 32, 0); }, Status::bad_image);
    reject([](u8 *, u8 *g, u8 *) { store32(g + 4, load32(g)); }, Status::bad_image);
    reject([](u8 *, u8 *, u8 *r) { store32(r + 32, 0x1000); }, Status::unsupported);
    reject([](u8 *, u8 *g, u8 *r) { store32(r + 40, load32(g)); }, Status::bad_image);
    reject([](u8 *, u8 *g, u8 *) { store16(g + 12, 0); }, Status::bad_image);
    Device device(seed);
    Disk disk(device.io);
    require(disk.mount() == Status::ok &&
                disk.create(0010600, 1, 2) == std::unexpected(Status::unsupported) &&
                !disk.dirty() && !device.edits,
            "unsupported type does not start an edit");
    auto root = disk.inode(root_inode);
    auto *record = device.bytes.data() + root->blocks[0] * 1024;
    store16(record + 4, 0);
    Directory directory(disk);
    require(directory.lookup(*root, "..") == std::unexpected(Status::bad_image) &&
                disk.begin() == Status::bad_image && !device.edits,
            "malformed record stops writes");

    Device readonly(seed);
    readonly.io.read_only = true;
    Disk frozen(readonly.io);
    require(frozen.mount() == Status::ok && frozen.read_only() && !frozen.dirty() &&
                frozen.create(mode_regular, 1, 1) == std::unexpected(Status::read_only) &&
                !readonly.edits,
            "respect read-only lease");
}

void limits(const std::vector<u8> &seed) {
    Device device(seed);
    Disk disk(device.io);
    require(disk.mount() == Status::ok, "allocation fixture");
    auto node = make(disk);
    require(disk.sync() == Status::ok, "publish allocation fixture");
    auto *super = device.bytes.data() + 1024;
    const auto per = load32(super + 40);
    const auto groups = load32(super) / per;
    auto other = disk.create(mode_regular, 0, 0, per + 1);
    require(other && other->number == per + 1, "parent group locality");
    drop(disk, *other);
    require(disk.sync() == Status::ok, "release in another group");

    // Advertise just three free data blocks and no vacant inode.
    for (u32 i = 0; i < groups; ++i) {
        auto *group = super + 1024 + i * 32;
        auto *bits = device.bytes.data() + 1024 * load32(group);
        memset(bits, 0xff, 1024);
        if (!i)
            bits[127] = 0x1f;
        memset(device.bytes.data() + 1024 * load32(group + 4), 0xff, 1024);
        store16(group + 12, !i ? 3 : 0);
        store16(group + 14, 0);
    }
    store32(super + 12, 3);
    store32(super + 16, 0);
    Disk full(device.io);
    require(full.mount() == Status::ok, "mount near-full groups");
    const auto before = device.edits;
    const u8 payload[2048] = {37};
    require(full.create(mode_regular, 1, 1) == std::unexpected(Status::limit) &&
                full.write(node, (12 + 256 + 256 * 256) * 1024, {payload, 1}) ==
                    std::unexpected(Status::limit) &&
                full.write(node, UINT64_MAX, {payload, 1}) == std::unexpected(Status::too_large) &&
                !full.dirty() && device.edits == before,
            "no partial reservations");
    require(full.write(node, 12 * 1024, {payload, sizeof(payload)}) == sizeof(payload) &&
                !full.free_blocks() && full.write(node, 12 * 1024, {payload, 1}) == 1,
            "count common indirect blocks once and permit overwrites");
}

void unlinked(const std::vector<u8> &seed) {
    Device device(seed);
    Disk disk(device.io);
    Directory dir(disk);
    require(disk.mount() == Status::ok, "unlink fixture");
    auto root = disk.inode(root_inode);
    const auto free = disk.free_inodes();
    auto old = make(disk);
    const u8 data[] = {11, 22, 33};
    require(root && dir.insert(*root, "name", old) == Status::ok &&
                disk.write(old, 0, {data, 3}) == 3 && dir.erase(*root, "name") == Status::ok,
            "unlink while open");
    old.links = 0;
    require(disk.save(old) == Status::ok, "persist zero links");
    const auto held = disk.inode(old.number);
    require(held && !held->links && held->generation == old.generation,
            "an allocated orphan remains addressable");
    expect(disk, *held, 0, {data, 3});
    auto replacement = make(disk);
    require(replacement.number != old.number &&
                dir.insert(*root, "name", replacement) == Status::ok &&
                disk.write(old, 3, {data, 3}) == 3 && disk.truncate(old, 5) == Status::ok,
            "open inode survives name reuse");
    expect(disk, old, 3, {data, 2});
    drop(disk, old);
    auto next = make(disk);
    require(dir.insert(*root, "stale", *held) == Status::interrupted &&
                dir.replace(*root, "name", next) == Status::ok,
            "reject stale identity and replace");
    replacement.links = 0;
    require(disk.save(replacement) == Status::ok && disk.write(replacement, 0, {data, 3}) == 3 &&
                dir.lookup(*root, "name") == next.number && !next.size,
            "replaced file remains open");
    expect(disk, replacement, 0, {data, 3});
    drop(disk, replacement);
    require(dir.erase(*root, "name") == Status::ok, "retire last name");
    drop(disk, next);
    require(disk.free_inodes() == free && disk.sync() == Status::ok, "last close releases orphan");
}

void interrupted(const std::vector<u8> &seed) {
    Device source(seed);
    Disk initial(source.io);
    require(initial.mount() == Status::ok, "failure fixture");
    auto file = make(initial);
    require(initial.sync() == Status::ok, "publish failure fixture");
    const u8 byte = 67;
    unsigned last = 0;
    for (unsigned cut = 0; cut <= last; ++cut) {
        Device device(source.bytes);
        device.cut = cut;
        Disk disk(device.io);
        require(disk.mount() == Status::ok, "mount before cut");
        auto node = file;
        const auto result = disk.write(node, 12 * 1024 + 17, {&byte, 1});
        const auto rc = result ? disk.sync() : result.error();
        if (!cut) {
            require(rc == Status::ok, "fault-free write");
            last = device.edits;
            continue;
        }
        require(rc == Status::unavailable && disk.read_only() && disk.sync() == rc &&
                    disk.save(node) == rc && device.edits == cut,
                "no writes after transport failure");
        Disk restored(device.io);
        require(restored.mount() == Status::ok, "remount after interrupted edit");
        if (cut != 1 && cut != last)
            require(restored.dirty() && restored.read_only() &&
                        restored.begin() == Status::read_only &&
                        restored.sync() == Status::read_only && device.edits == cut,
                    "partial edit stays dirty and read-only");
        else
            require(!restored.dirty() &&
                        restored.inode(file.number)->size == (cut == 1 ? 0 : 12 * 1024 + 18),
                    "clean marker visible only outside incomplete data writes");
    }
}

void exercise(const std::string &dir, unsigned block, unsigned record) {
    const auto b = std::to_string(block), i = std::to_string(record);
    const auto path = dir + "/volume-" + b + "-" + i;
    run("mke2fs -q -F -t ext2 -O none,filetype,sparse_super,large_file -E lazy_itable_init=0 -g "
        "1024 -m 0 -b " +
        b + " -I " + i + " " + path + " 8M");
    const auto seed = read_file(path);
    round_trip(path, seed, block);
    if (block == 1024 && record == 128) {
        rejection(seed);
        limits(seed);
        unlinked(seed);
        interrupted(seed);
    }
}
} // namespace

namespace services::fs {
Status SectorIO::read(u64 sector, void *buffer, usize count) {
    auto &device = *static_cast<Device *>(context);
    device.bounds(sector, count);
    std::memcpy(buffer, device.bytes.data() + 512 * sector, 512 * count);
    return Status::ok;
}

Status SectorIO::write(u64 sector, const void *buffer, usize count) {
    auto &device = *static_cast<Device *>(context);
    device.bounds(sector, count);
    if (++device.edits == device.cut)
        return Status::unavailable;
    if (sector == 2) {
        const bool clean = ext2::load16(static_cast<const u8 *>(buffer) + 58) == 1;
        if (clean)
            require(device.durable, "clean marker before data barrier");
        device.published = false;
    } else {
        require(device.published, "write before durable dirty marker");
    }
    device.durable = false;
    std::memcpy(device.bytes.data() + 512 * sector, buffer, 512 * count);
    return Status::ok;
}

Status SectorIO::flush() {
    auto &device = *static_cast<Device *>(context);
    if (++device.edits == device.cut)
        return Status::unavailable;
    device.published = ext2::load16(device.bytes.data() + 1024 + 58) == 0;
    device.durable = true;
    return Status::ok;
}
} // namespace services::fs

int main() {
    char name[] = "ext2-check-XXXXXX";
    require(mkdtemp(name), "temporary volume directory");
    std::fprintf(stderr, "ext2 test images in %s\n", name);
    for (unsigned block : {1024, 2048, 4096})
        for (unsigned record : {128, 256})
            exercise(name, block, record);
    std::filesystem::remove_all(name);
    std::puts("ext2 volume checks passed");
}
