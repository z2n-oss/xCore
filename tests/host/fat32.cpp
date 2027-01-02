#include "services/fat32/request.hpp"
#include "services/files/transfer.hpp"
#include "client/files.hpp"
#include "sparse.hpp"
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
    unsigned fat_reads{}, writes{}, barriers{}, operations{}, fail_at{};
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

namespace fs = services::fs;
using services::FileOp;
using services::message;
using Kind = services::fat32::Kind;

struct Handles {
    std::map<u64, u64> keys;

    u64 open(FileSystem &files, u64 handle, const char *name, u64 flags = fs::access_mask) {
        require(files.open(name, flags, {}, Handle{handle}).has_value(), "activate open");
        return keys.at(handle);
    }
};

struct Owner {
    Volume disk;
    Catalog index;
    FileSystem files;

    Owner(Device &device, fs::Volume &memory, Handles &handles)
        : disk(device.io), index(memory.memory), files(disk, index, {&handles}) {
        require(disk.mount() == Status::ok && files.attach() == Status::ok &&
                    files.collect() == Status::ok,
                "service attach and rearm");
    }
};

void expect(FileSystem &files, u64 key, const std::string &content) {
    std::string actual(content.size() + 1, '!');
    require(files.extent(key) == content.size() &&
                files.read_at(key, 0, reinterpret_cast<u8 *>(actual.data()), actual.size()) ==
                    content.size() &&
                actual == content + "!",
            "open description bytes");
}

// The retained directory locator is authoritative. A sequential reader can
// continue at its last verified cluster, including across fragmented files.
void chain_points() {
    Device device;
    fs::Volume memory;
    Handles handles;
    Owner owner(device, memory, handles);
    auto &files = owner.files;
    const auto a = handles.open(files, 1, "/A", fs::create | fs::access_mask);
    const auto b = handles.open(files, 2, "/B", fs::create | fs::access_mask);
    std::string original;
    for (unsigned i = 0; i < 80; ++i) {
        std::string part(page_size, char(i));
        require(files.write_at(a, 0, bytes(part), true) &&
                    files.write_at(b, 0, bytes(std::string(sector_size, char(~i))), true),
                "interleaved appends");
        original += part;
    }
    expect(files, a, original);
    const auto before = device.fat_reads;
    for (usize i = 0; i < original.size(); i += sector_size) {
        u8 byte;
        require(files.read_at(a, i, &byte, 1) == 1 && byte == u8(original[i]),
                "follow the next verified extent");
    }
    // One sector for the directory's first link, one for the previous point
    // and one possible boundary crossing. Earlier sectors stay untouched.
    require(device.fat_reads - before <= 3 * (original.size() / sector_size),
            "repeated prefix walk");
    require(files.write("/A", bytes("new"), Mode::replace) == Status::ok &&
                files.write_at(b, 0, bytes(original), true) &&
                files.write_at(a, sector_size * 4, bytes("end"), false),
            "truncate, reuse and grow after a seek");
    std::string expected = "new";
    expected.resize(sector_size * 4);
    expect(files, a, expected + "end");
    require(files.sync() == Status::ok, "publish cursor fixture");

    fs::Volume fault(memory);
    Owner interrupted(device, fault, handles);
    expect(interrupted.files, a, expected + "end");
    device.fail_at = device.operations + 1;
    require(interrupted.files.write_at(a, 0, bytes("!"), true) ==
                std::unexpected(Status::unavailable),
            "fail a mutation after warming the prefix");
    device.fail_at = 0;
    Owner restarted(device, fault, handles);
    require(restarted.files.extent(a) == std::unexpected(Status::interrupted),
            "a point cannot restore an interrupted locator");

    // A read may have reached the last cluster before the owner was lost.
    // A restarted owner must follow the on-disk links from the beginning.
    const auto first = files.inspect("/A")->reference.first;
    device.set(first, 0x0fffffff);
    fs::Volume copy(memory);
    Owner short_chain(device, copy, handles);
    u8 untouched = 42;
    require(short_chain.files.read_at(a, sector_size * 4, &untouched, 1) ==
                    std::unexpected(Status::bad_image) &&
                untouched == 42,
            "never trust recovered traversal state");
    const auto writes = device.writes;
    fs::Volume again(memory);
    Owner shortened(device, again, handles);
    require(shortened.files.write_at(a, 0, bytes("!"), true) ==
                    std::unexpected(Status::bad_image) &&
                device.writes == writes,
            "check length before appending on recovery");
    device.set(first, first + 1);
    device.set(first + 1, first);
    fs::Volume cyclic(memory);
    Owner loop(device, cyclic, handles);
    require(loop.files.read_at(a, sector_size, &untouched, 1) == 1 &&
                loop.files.write_at(a, 0, bytes("!"), true) == std::unexpected(Status::bad_image) &&
                device.writes == writes,
            "cycle after a previously read prefix");
}

void paths() {
    const auto root = fs::route("/", {1}, {2});
    const auto child = fs::route("data/file", {1}, {2});
    const auto temporary = fs::route("//tmp", {1}, {2});
    const auto archive = fs::route("boot/LICENSE", {1}, {2});
    require(root && root->port.value == 2 && child && child->port.value == 2 &&
                equal(child->path, "data/file") && temporary && temporary->port.value == 1 &&
                equal(temporary->path, "/tmp") && archive && archive->port.value == 1 &&
                fs::route("/./tmp-other", {}, {2})->port.value == 2 &&
                fs::route(".//../tmp/./a", {1}, {2})->port.value == 1 &&
                fs::route("/./boot", {}, {2}) == std::unexpected(Status::denied) &&
                fs::route("/boot", {}, {2}) == std::unexpected(Status::denied) &&
                fs::route("/tmp", {}, {2}) == std::unexpected(Status::denied) &&
                fs::route("/", {1}, {})->port.value == 1,
            "mount grant isolation");
    const auto inherited = fs::route("../file", {1}, {2}, "/tmp/owner");
    const auto isolated = fs::route("tmp/item", {1}, {2}, "/home");
    char joined[32];
    require(inherited && isolated && inherited->port.value == 1 && isolated->port.value == 2 &&
                inherited->bytes() == sizeof("/tmp/owner/../file") &&
                fs::route("entry", {}, {2}, "/boot") == std::unexpected(Status::denied),
            "relative names follow the inherited mount");
    inherited->copy(joined, inherited->bytes());
    require(equal(joined, "/tmp/owner/../file"), "search component discarded");

    Device device;
    fs::Volume memory;
    Handles handles;
    Owner owner(device, memory, handles);
    auto &files = owner.files;
    Event e{};
    char names[page_size * 2]{};
    const Buffer shared{names, sizeof(names)};
    std::string name = "/";
    for (unsigned i = 0; i < 255; ++i)
        name += "文";
    e.message = message(FileOp::write);
    std::memcpy(names, name.c_str(), name.size() + 1);
    e.message.args[2] = name.size() + 1;
    e.message.length = 4;
    std::memcpy(e.message.text, "a\0bc", 4);
    require(handle(files, e, shared).has_value(), "packed name and inline payload");
    expect(owner.disk, name.c_str(), std::string("a\0bc", 4));
    e.message = message(FileOp::list);
    e.message.text[0] = '/';
    require(handle(files, e) == std::unexpected(Status::too_large), "long result requires grant");
    e.message.args[2] = 2;
    names[1] = 0;
    const auto row = handle(files, e, shared);
    require(row && row->args[0] && !row->length && row->args[3] == name.size() - 1 &&
                name.compare(1, name.size() - 1, names, row->args[3]) == 0,
            "complete borrowed UTF-8 result");
    e.message = message(FileOp::rename);
    const std::string target = "/" + std::string(127, 'a');
    std::memcpy(names, name.c_str(), name.size() + 1);
    std::memcpy(names + name.size() + 1, target.c_str(), target.size() + 1);
    e.message.args[2] = name.size() + 1;
    e.message.args[3] = target.size() + 1;
    names[5] = 0;
    require(handle(files, e, shared) == std::unexpected(Status::invalid), "embedded NUL");
    names[5] = name[5];
    require(handle(files, e, {names, name.size()}) == std::unexpected(Status::invalid) &&
                handle(files, e, shared) && files.inspect(target.c_str()) &&
                !files.inspect(name.c_str()),
            "packed rename bounds");
    e.message.args[3] = UINT64_MAX;
    require(handle(files, e, shared) == std::unexpected(Status::invalid), "overflowing path sizes");
    for (auto *reserved : {"/XC$OPEN", "/xc$oPen/1"}) {
        e.message = message(FileOp::stat);
        copy_string(e.message.text, fs::path_size, reserved);
        require(handle(files, e) == std::unexpected(Status::denied), "reserved component");
    }
}

void identities() {
    Device device;
    fs::Volume memory;
    Handles handles;
    Owner owner(device, memory, handles);
    auto &files = owner.files;
    require(files.create("/P", true) == Status::ok &&
                files.write("/P/long name.txt", bytes("before"), Mode::replace) == Status::ok &&
                files.write("/victim", bytes("old"), Mode::replace) == Status::ok,
            "prepare handles");
    const auto a = handles.open(files, 1, "/P/long name.txt");
    const auto alias = handles.open(files, 2, "/P/LONGNA~4.TXT", fs::readable);
    const auto victim = handles.open(files, 3, "/victim");
    require(a != alias && files.clear(alias) == Status::denied &&
                files.write_at(alias, 0, bytes("x"), false) == std::unexpected(Status::denied),
            "independent grants and access rights");
    require(files.open("/victim", fs::writable | fs::truncate, {}, Handle{3}) ==
                    std::unexpected(Status::denied) &&
                files.open("/new", fs::readable | fs::create, {}, Handle{3}) ==
                    std::unexpected(Status::denied) &&
                !files.inspect("/new"),
            "failed bind before mutation");
    expect(files, victim, "old");
    require(files.rename("/P", "/parent") == Status::ok &&
                files.write("/parent/LONGNA~4.TXT", bytes("updated"), Mode::replace) ==
                    Status::ok &&
                files.rename("/parent/long name.txt", "/victim") == Status::ok,
            "move and replace");
    expect(files, alias, "updated");
    expect(files, victim, "old");
    const auto append = files.write_at(a, 999, bytes("!"), true);
    require(append && append->offset == 7 && append->count == 1, "append chooses live EOF");
    expect(owner.disk, "/victim", "updated!");
    require(files.clear(victim) == Status::ok && files.extent(victim) == 0 && files.extent(a) == 8,
            "clear follows the replaced object");
    require(files.write_at(victim, 0, bytes("old"), false).has_value(), "restore detached content");
    require(files.remove("/victim", Kind::file) == Status::ok &&
                files.write("/victim", bytes("new"), Mode::replace) == Status::ok &&
                files.sync() == Status::ok,
            "open unlink, reuse and checkpoint");
    u64 cursor{};
    unsigned count{};
    do {
        auto item = files.next("/", cursor);
        require(item && !equal(item->name, "XC$OPEN"), "private directory hidden");
        count += bool(cursor);
    } while (cursor);
    require(count == 2, "public root listing");

    fs::Volume copy(memory);
    Owner recovered(device, copy, handles);
    expect(recovered.files, a, "updated!");
    expect(recovered.files, victim, "old");
    expect(recovered.disk, "/victim", "new");
    handles.keys.erase(1);
    handles.keys.erase(3);
    require(recovered.files.collect() == Status::ok &&
                recovered.files.extent(a) == std::unexpected(Status::denied),
            "close independent descriptions");
    expect(recovered.files, alias, "updated!");
    handles.keys.clear();
    require(recovered.files.collect() == Status::ok && !recovered.disk.inspect("/XC$OPEN") &&
                copy.pages.size() == 1 && recovered.files.sync() == Status::ok,
            "final close reclaims detached storage");
    expect(recovered.disk, "/victim", "new");

    const auto empty = handles.open(recovered.files, 4, "/victim", fs::access_mask | fs::truncate);
    require(recovered.files.remove("/victim", Kind::file) == Status::ok &&
                recovered.files.create("/victim", false) == Status::ok &&
                recovered.files.write_at(empty, 0, bytes("kept"), false).has_value(),
            "reused empty slot");
    expect(recovered.disk, "/victim", "");
    expect(recovered.files, empty, "kept");
    Owner dirty(device, copy, handles);
    require(dirty.disk.read_only() && dirty.files.write_at(empty, 0, bytes("!"), false) ==
                                          std::unexpected(Status::read_only),
            "dirty service restart");
    expect(dirty.files, empty, "kept");
}

void retained() {
    Device device;
    fs::Volume memory;
    Handles handles;
    Owner owner(device, memory, handles);
    auto &files = owner.files;
    memory.allowance = 0;
    require(files.open("/entry", fs::access_mask | fs::create, {}, Handle{1}) ==
                    std::unexpected(Status::no_memory) &&
                handles.keys.empty() && !device.writes,
            "metadata preflight");
    memory.allowance = -1;
    for (u64 fd = 1; fd <= 257; ++fd)
        handles.open(files, fd, "/entry", fs::access_mask | fs::create);
    require(memory.pages.size() > 3 && files.sync() == Status::ok, "sparse grant growth");
    const auto key = handles.keys.at(257);
    auto append = message(FileOp::append_at);
    append.args[2] = page_size + 7;
    std::string input(append.args[2], 'x');
    input[13] = 0;
    require(fs::transfer(files, key, append, {input.data(), input.size()}).has_value() &&
                files.sync() == Status::ok,
            "binary transfer");
    handles.keys.clear();
    handles.keys.emplace(257, key);
    Owner recovered(device, memory, handles);
    expect(recovered.files, key, input);
    require(memory.pages.size() <= 3, "sparse low water");
    handles.keys.clear();
    require(recovered.files.collect() == Status::ok && memory.pages.size() == 1,
            "release last sparse page");

    Catalog mismatch(memory.memory);
    require(mismatch.attach(1) == Status::invalid, "reject changed volume serial");
    Device other;
    fs::Volume fresh;
    Owner external(other, fresh, handles);
    require(external.disk.create("/XC$OPEN", true) == Status::ok &&
                external.disk.write("/XC$OPEN/1", 0, bytes("foreign")) == 7,
            "external directory");
    handles.open(external.files, 3, "/value", fs::access_mask | fs::create);
    require(external.files.remove("/value", Kind::file) == Status::conflict &&
                external.disk.inspect("/value"),
            "no takeover on name collision");
    expect(external.disk, "/XC$OPEN/1", "foreign");
}

void failed_open() {
    Device device;
    fs::Volume memory;
    Handles handles;
    Owner owner(device, memory, handles);
    auto &files = owner.files;
    const auto a = handles.open(files, 1, "/a", fs::access_mask | fs::create);
    const auto b = handles.open(files, 2, "/b", fs::access_mask | fs::create);
    require(files.write_at(a, 0, bytes("secret"), false) && files.sync() == Status::ok,
            "prepare failed open");
    device.fail_at = device.operations + 1;
    require(files.open("/a", fs::access_mask | fs::truncate, {}, Handle{3}) ==
                    std::unexpected(Status::unavailable) &&
                handles.keys.contains(3),
            "fail after lease binding");
    Owner recovered(device, memory, handles);
    require(recovered.files.extent(handles.keys.at(3)) == std::unexpected(Status::denied) &&
                recovered.files.extent(a) == std::unexpected(Status::interrupted),
            "failed provisional grant and ambiguous locator");
    expect(recovered.files, b, "");
    const auto fresh = handles.open(recovered.files, 4, "/a");
    require(fresh != handles.keys.at(3), "never reuse failed provisional key");
    expect(recovered.files, fresh, "secret");
}

void failed_replacement() {
    unsigned last{};
    for (unsigned cut = 0; cut <= last; ++cut) {
        Device device;
        fs::Volume memory;
        Handles handles;
        Owner owner(device, memory, handles);
        auto &files = owner.files;
        const auto a = handles.open(files, 1, "/A", fs::access_mask | fs::create);
        const auto b = handles.open(files, 2, "/B", fs::access_mask | fs::create);
        const auto c = handles.open(files, 3, "/C", fs::access_mask | fs::create);
        require(files.write_at(a, 0, bytes("left"), false) &&
                    files.write_at(b, 0, bytes("right"), false) &&
                    files.remove("/C", Kind::file) == Status::ok && files.sync() == Status::ok,
                "prepare replacement");
        device.operations = 0;
        device.fail_at = cut;
        const auto changed = files.rename("/A", "/B");
        const auto result = changed == Status::ok ? files.sync() : changed;
        if (!cut)
            last = device.operations;
        require(result == (cut ? Status::unavailable : Status::ok),
                "fail each replacement write or flush");
        Owner recovered(device, memory, handles);
        expect(recovered.files, c, "");
        if (changed == Status::ok) {
            expect(recovered.files, a, "left");
            expect(recovered.files, b, "right");
        } else {
            require(recovered.files.extent(a) == std::unexpected(Status::interrupted) &&
                        recovered.files.extent(b) == std::unexpected(Status::interrupted),
                    "interrupted replacement cannot redirect either handle");
        }
    }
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
    slots[13] = 0xe1; // Checksum of FRESH   TXT, unrelated to the current short name.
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

    slots[32 + 11] &= ~1u;
    require(recovery.remove(path.c_str()) == Status::ok &&
                recovery.create("/FRESH.TXT") == Status::ok && recovery.sync() == Status::ok,
            "reuse a short slot after an orphaned long record");
    Volume reused(device.io);
    require(reused.mount() == Status::ok && reused.inspect("/FRESH.TXT") &&
                !reused.inspect("/short.txt"),
            "an old long name cannot follow a new short record with a matching checksum");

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

namespace services::fs {
using namespace services::fat32;

Status Leases::bind(abi::ReplyToken, Handle handle, u64 key) {
    auto &handles = *static_cast<Handles *>(context);
    return handles.keys.emplace(handle.value, key).second ? Status::ok : Status::denied;
}

Result<bool> Leases::live(u64 key) {
    for (const auto &item : static_cast<Handles *>(context)->keys)
        if (item.second == key)
            return true;
    return false;
}

Status SectorIO::read(u64 lba, void *buffer, usize count) {
    auto &device = *static_cast<Device *>(context);
    require(count && count <= media::bulk && lba + count <= sectors, "bounded read");
    if (lba >= Device::fat && lba < Device::fat + Device::stride)
        ++device.fat_reads;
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
} // namespace services::fs

int main() {
    operations(1);
    operations(8);
    names();
    validation();
    imported();
    interruption();
    chain_points();
    paths();
    identities();
    retained();
    failed_open();
    failed_replacement();
    std::puts("FAT32 volume, namespace, leases and checkpoint checks passed");
}
