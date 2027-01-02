#include "protocol/files.hpp"
#include "services/ext2/catalog.hpp"
#include "sparse.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
using namespace services::ext2;
namespace fs = services::fs;

void require(bool ok, const char *reason) {
    if (!ok) {
        std::fprintf(stderr, "ext2 catalog: %s\n", reason);
        std::exit(1);
    }
}

struct State {
    std::vector<u8> bytes;
    fs::Volume region;
    std::map<u64, u64> handles;
    std::set<u64> live;
    u64 probes{}, watch{}, visits{};
    bool error{}, cancel{};

    explicit State(const std::vector<u8> &image) : bytes(image) {}
};

struct Server {
    State &state;
    fs::SectorIO io;
    Disk disk;
    Directory dir;
    Catalog catalog;

    explicit Server(State &state, bool attach = true)
        : state(state), io{&state, state.bytes.size() / 512}, disk(io), dir(disk),
          catalog(disk, state.region.memory, {&state}) {
        require(disk.mount() == Status::ok, "mount");
        if (attach)
            require(catalog.attach() == Status::ok, "restore leases");
    }

    Inode file(const char *name = "file") {
        const auto root = disk.inode(root_inode);
        const auto number = dir.lookup(*root, name);
        require(bool(number), "fixture name");
        return *disk.inode(*number);
    }

    u64 bind(u64 id, const Inode &node, u64 rights = fs::access_mask) {
        auto pending = catalog.bind({}, Handle{id}, rights);
        require(bool(pending), "bind lease");
        const auto key = state.handles.at(id);
        require(catalog.access(key) == std::unexpected(Status::denied),
                "no access before publication");
        pending->publish(node);
        return key;
    }

    void hide(Inode &node) {
        auto root = disk.inode(root_inode);
        require(catalog.preserve(node) == Status::ok && node.links == 2 &&
                    catalog.visible_links(node) == 1 && dir.erase(*root, "file") == Status::ok,
                "stage hidden link");
        --node.links;
        require(disk.save(node) == Status::ok && catalog.visible_links(node) == 0 &&
                    disk.sync() == Status::ok,
                "checkpoint orphan");
    }
};

std::vector<u8> seed(const std::string &path) {
    require(!std::system(("mke2fs -q -F -t ext2 -O none,filetype,sparse_super,large_file "
                          "-m 0 -b 4096 -I 256 " +
                          path + " 4M")
                             .c_str()),
            "mke2fs");
    State state(std::vector<u8>(4 << 20));
    std::ifstream image(path, std::ios::binary);
    require(bool(image.read(reinterpret_cast<char *>(state.bytes.data()), state.bytes.size())),
            "load disposable image");
    Server server(state, false);
    auto root = server.disk.inode(root_inode);
    auto hidden = server.disk.create(mode_directory | 0700, 0, 0);
    auto data = server.disk.create(mode_regular | 0640, 61, 27);
    require(root && hidden && data, "private namespace");
    ++root->links;
    ++hidden->links;
    const u8 body[] = {26, 7};
    require(server.dir.initialize(*hidden, *root) == Status::ok &&
                server.dir.insert(*root, ".orphans", *hidden) == Status::ok &&
                server.dir.insert(*root, "file", *data) == Status::ok &&
                server.disk.write(*data, 0, {body, sizeof(body)}) == sizeof(body) &&
                server.disk.sync() == Status::ok,
            "seed private directory and file");
    return std::move(state.bytes);
}

void check(const State &state, const std::string &path) {
    std::ofstream image(path, std::ios::binary | std::ios::trunc);
    image.write(reinterpret_cast<const char *>(state.bytes.data()), state.bytes.size());
    image.close();
    require(bool(image) && !std::system(("e2fsck -fn " + path).c_str()), "offline checkpoint");
}

void pending(const std::vector<u8> &image) {
    State state(image);
    Server owner(state);
    auto &catalog = owner.catalog;
    state.region.allowance = 0;
    require(catalog.bind({}, Handle{1}, fs::readable) == std::unexpected(Status::no_memory) &&
                state.handles.empty(),
            "population failure before bind");
    state.region.allowance = -1;
    state.cancel = true;
    require(catalog.bind({}, Handle{1}, fs::readable) == std::unexpected(Status::cancelled) &&
                state.region.pages.size() == 1,
            "last close races binding");
    state.cancel = false;
    state.error = true;
    require(catalog.bind({}, Handle{2}, fs::readable) == std::unexpected(Status::unavailable) &&
                state.region.pages.size() == 1,
            "failed arming cannot authorize a bound key");
    state.error = false;
    {
        auto waiting = catalog.bind({}, Handle{3}, fs::readable);
        require(bool(waiting), "provisional binding");
        State lost(state);
        Server replacement(lost);
        const auto key = replacement.bind(4, replacement.file(), fs::writable);
        require(
            key > lost.handles.at(3) &&
                replacement.catalog.access(lost.handles.at(2)) == std::unexpected(Status::denied) &&
                replacement.catalog.access(lost.handles.at(3)) == std::unexpected(Status::denied) &&
                replacement.catalog.access(key, fs::readable) == std::unexpected(Status::denied) &&
                replacement.catalog.access(key, fs::writable).has_value(),
            "never resurrect provisional grants");
    }
    require(state.region.pages.size() == 1, "rollback returns empty page");

    // Generation checking is independent of orderly last-close handling.
    auto old = owner.file();
    const auto key = owner.bind(5, old);
    const auto prior = old;
    auto root = owner.disk.inode(root_inode);
    old.links = 0;
    require(owner.dir.erase(*root, "file") == Status::ok && owner.disk.release(old) == Status::ok,
            "simulate a replaced inode");
    const auto replacement = owner.disk.create(mode_regular | 0600, 1, 1);
    require(replacement && replacement->number == prior.number &&
                replacement->generation != prior.generation && !catalog.opened(*replacement) &&
                catalog.access(key) == std::unexpected(Status::interrupted),
            "stale key cannot name a reused inode");
}

void sparse(const std::vector<u8> &image) {
    State state(image);
    Server owner(state);
    const auto node = owner.file();
    for (u64 i = 1; i <= 257; ++i) {
        auto key = owner.bind(i, node);
        if (i != 1 && i != 257)
            state.live.erase(key);
    }
    const auto peak = state.region.pages.size();
    require(peak > 3 && owner.catalog.collect() == Status::ok && state.region.pages.size() == 3,
            "return sparse middle pages");
    State restored(state);
    restored.probes = 0;
    Server next(restored);
    require(restored.probes == 2 && next.catalog.opened(node), "recover only live pages");
    restored.live.erase(restored.handles.at(1));
    restored.error = true;
    require(next.catalog.collect() == Status::unavailable, "failed probe retains rows");
    restored.error = false;
    require(next.catalog.collect() == Status::ok && next.catalog.opened(node) &&
                restored.region.pages.size() == 2,
            "promote independent open");
    restored.live.clear();
    require(next.catalog.collect() == Status::ok && !next.catalog.opened(node) &&
                restored.region.pages.size() == 1 && next.file().links == 1,
            "release grant high water");
}

void retention(const std::vector<u8> &image, const std::string &path) {
    State original(image);
    Server owner(original);
    auto node = owner.file();
    const auto a = owner.bind(1, node, fs::readable), b = owner.bind(2, node, fs::writable);
    require(owner.catalog.preserve(node) == Status::ok && node.links == 2,
            "stage a provisional orphan");
    {
        // The private link and the public name coexist until removal
        // commits. An interrupted owner cannot guess which one to drop.
        State partial(original.bytes);
        Server recovery(partial, false);
        require(recovery.disk.read_only() && recovery.catalog.attach() == Status::bad_image &&
                    partial.bytes == original.bytes,
                "refuse an ambiguous interrupted unlink without writing");
    }
    require(owner.catalog.undo(node) == Status::ok && node.links == 1 &&
                owner.catalog.visible_links(node) == 1,
            "undo staged name");
    owner.hide(node);
    check(original, path);
    State restored(original);
    Server next(restored);
    require(next.catalog.visible_links(node) == 0 && next.catalog.access(a, fs::readable) &&
                next.catalog.access(a, fs::writable) == std::unexpected(Status::denied) &&
                next.catalog.access(b, fs::writable),
            "restore rights and physical link");
    restored.live.erase(a);
    require(next.catalog.collect() == Status::ok && next.catalog.visible_links(node) == 0 &&
                next.catalog.access(a) == std::unexpected(Status::denied),
            "hidden leader handoff");
    auto held = next.catalog.access(b);
    const u8 datum = 33;
    require(held && next.disk.write(*held, 2, {&datum, 1}) == 1, "open after rename");
    restored.live.clear();
    require(next.catalog.collect() == Status::ok && !next.catalog.opened(node) &&
                next.disk.inode(node.number) == std::unexpected(Status::missing) &&
                next.disk.sync() == Status::ok,
            "last-close disk release");
    check(restored, path);

    State closed(original);
    closed.live.clear();
    Server after_close(closed);
    require(after_close.catalog.access(a) == std::unexpected(Status::denied) &&
                after_close.disk.inode(node.number) == std::unexpected(Status::missing) &&
                closed.region.pages.size() == 1 && !after_close.disk.dirty(),
            "recover a last close that raced listener loss");

    State cold(original.bytes);
    Server reboot(cold);
    require(reboot.disk.inode(node.number) == std::unexpected(Status::missing) &&
                !reboot.disk.dirty(),
            "cold orphan sweep");
    check(cold, path);

    require(owner.disk.begin() == Status::ok, "interrupt after dirty marker");
    State dirty(original.bytes);
    Server rescue(dirty);
    require(rescue.disk.read_only() && rescue.disk.inode(node.number) &&
                dirty.bytes == original.bytes &&
                rescue.catalog.bind({}, Handle{1}, fs::writable) ==
                    std::unexpected(Status::read_only),
            "no cleanup or write grants on dirty media");
}

// Force the protected directory to span multiple blocks. Unmatched names
// can be retired in-place without disrupting the directory cursor.
void sweep(const std::vector<u8> &image, const std::string &path) {
    State state(image);
    Server source(state);
    const auto before = source.disk.free_inodes();
    auto root = source.disk.inode(root_inode);
    auto hidden = source.file(".orphans");
    const auto block = source.disk.block_size();
    for (u64 id = 1; hidden.size == block; ++id) {
        auto node = source.disk.create(mode_regular | 0600, 12, 17);
        require(node && source.dir.insert(*root, "transient", *node) == Status::ok,
                "create transient name");
        source.bind(id, *node);
        require(source.catalog.preserve(*node) == Status::ok &&
                    source.dir.erase(*root, "transient") == Status::ok,
                "retain hidden object");
        --node->links;
        require(source.disk.save(*node) == Status::ok, "retire visible link");
        hidden = *source.disk.inode(hidden.number);
    }
    require(source.disk.sync() == Status::ok, "checkpoint many orphans");
    u64 cursor = block;
    const auto last = source.dir.next(hidden, cursor);
    require(last && cursor == hidden.size, "last record at block boundary");
    state.watch = u64(hidden.blocks[0]) * (block / 512);
    require(
        source.dir.erase_at(hidden, cursor - 4, last->name, last->number) == Status::interrupted &&
            source.dir.erase_at(hidden, cursor, "other", last->number) == Status::interrupted &&
            source.dir.erase_at(hidden, cursor, last->name, root_inode) == Status::interrupted &&
            !state.visits && !source.disk.dirty(),
        "revalidate only the selected block");

    State cold(state.bytes);
    Server restarted(cold);
    const auto after = restarted.file(".orphans");
    require(!restarted.disk.dirty() && restarted.disk.free_inodes() == before &&
                restarted.dir.empty(after) == true,
            "checkpoint cold cleanup exactly once");
    check(cold, path);
}

void reject(const std::vector<u8> &image) {
    State state(image);
    Server owner(state);
    auto file = owner.file();
    auto root = owner.disk.inode(root_inode);
    const auto key = owner.bind(1, file);
    ++file.links;
    require(owner.dir.insert(*root, "another", file) == Status::ok &&
                owner.disk.save(file) == Status::ok && owner.catalog.preserve(file) == Status::ok &&
                file.links == 2,
            "other public name prevents orphaning");
    auto hidden = owner.file(".orphans");
    ++file.links;
    require(owner.dir.insert(hidden, "foreign", file) == Status::ok &&
                owner.disk.save(file) == Status::ok && owner.disk.sync() == Status::ok,
            "foreign private name");
    State changed(state);
    Server foreign(changed, false);
    require(foreign.catalog.attach() == Status::bad_image &&
                foreign.catalog.access(key) == std::unexpected(Status::denied) &&
                changed.bytes == state.bytes,
            "reject unexpected name before deletion");
    hidden.mode |= 0004;
    require(owner.disk.save(hidden) == Status::ok && owner.disk.sync() == Status::ok,
            "make namespace public");
    Server exposed(state, false);
    require(exposed.catalog.attach() == Status::denied, "require exclusive private directory");
}
} // namespace

namespace services::fs {
Status SectorIO::read(u64 lba, void *buffer, usize count) {
    auto &state = *static_cast<State *>(context);
    require(lba + count <= sectors && count <= 8, "read bounds");
    if (state.watch && lba == state.watch)
        ++state.visits;
    std::memcpy(buffer, state.bytes.data() + lba * 512, count * 512);
    return Status::ok;
}

Status SectorIO::write(u64 lba, const void *buffer, usize count) {
    auto &state = *static_cast<State *>(context);
    require(lba + count <= sectors && count <= 8, "write bounds");
    std::memcpy(state.bytes.data() + lba * 512, buffer, count * 512);
    return Status::ok;
}

Status SectorIO::flush() {
    return Status::ok;
}

Status Leases::bind(abi::ReplyToken, Handle lease, u64 key) {
    auto &state = *static_cast<State *>(context);
    if (!state.handles.emplace(lease.value, key).second)
        return Status::denied;
    if (!state.cancel)
        require(state.live.insert(key).second, "no reused live key");
    return Status::ok;
}

Result<bool> Leases::live(u64 key) {
    auto &state = *static_cast<State *>(context);
    ++state.probes;
    if (state.error)
        return std::unexpected(Status::unavailable);
    return state.live.contains(key);
}
} // namespace services::fs

int main() {
    char name[] = "ext2-catalog-XXXXXX";
    const auto fd = mkstemp(name);
    require(fd >= 0 && !close(fd), "private volume");
    const auto image = seed(name);
    pending(image);
    sparse(image);
    retention(image, name);
    sweep(image, name);
    reject(image);
    require(!std::remove(name), "retire private volume");
    std::puts("ext2 catalog checks passed");
}
