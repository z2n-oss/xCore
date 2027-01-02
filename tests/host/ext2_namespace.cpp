#include "services/ext2/namespace.hpp"
#include "sparse.hpp"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

namespace {
using namespace services::ext2;
using services::FileOp;
using services::identity::Credentials;
namespace fs = services::fs;

void require(bool ok, const char *reason) {
    if (!ok) {
        std::fprintf(stderr, "ext2 namespace: %s\n", reason);
        std::exit(1);
    }
}

constexpr Credentials owner{{7}, 1, 1};
constexpr u32 groups[] = {1, 3, 6};
constexpr Credentials member{{9}, 2, 2, groups, 3};
constexpr Credentials other{{10}, 4, 4, nullptr, 0, true};
constexpr Credentials system_actor{{}, 0, 0};
constexpr auto make = fs::create | fs::writable;

struct Fixture {
    int fd;
    fs::Volume region;
    fs::SectorIO io{&fd, 4 << 11};
    Disk disk{io};
    Directory dir{disk};
    u64 lease{};
    Catalog catalog{disk, region.memory, {&lease}};
    Namespace user{disk, catalog, owner};
    Namespace guest{disk, catalog, member};
    Namespace foreigner{disk, catalog, other};
    Namespace identity{disk, catalog, system_actor, true};

    explicit Fixture(int fd) : fd(fd) {
        require(disk.mount() == Status::ok, "mount");
        auto root = disk.inode(root_inode);
        require(root && root->uid == 1 && root->gid == 1, "public root");
        auto anchor = [&](const char *name, u16 mode) {
            auto node = disk.create(mode_directory | mode, 0, 0);
            require(bool(node), "allocate anchor");
            ++root->links;
            ++node->links;
            require(dir.initialize(*node, *root) == Status::ok &&
                        dir.insert(*root, name, *node) == Status::ok,
                    "insert anchor");
        };
        anchor(".orphans", 0700);
        anchor("etc", 0700);
        anchor("tmp", 01777);
        anchor("boot", 0555);
        anchor("home", 0755);
        require(disk.sync() == Status::ok && catalog.attach() == Status::ok, "attach");
    }

    void accounts() {
        Namespace invalid(disk, catalog, system_actor);
        Namespace wrong(disk, catalog, owner, true);
        constexpr Credentials nobody{{}, 1, 1};
        require(invalid.lookup("/") == std::unexpected(Status::denied) &&
                    wrong.home("/home/abc", 1, 1) == Status::denied &&
                    Namespace(disk, catalog, nobody).lookup("/") == std::unexpected(Status::denied),
                "no ambient identity");
        for (const auto *name : {"/home", "/home/", "/home/..", "/home//a", "/home/a/b",
                                 "/home/9bad", "/home/../../user", "/etc/user"})
            require(identity.home(name, 1, 1) == Status::denied, "canonical home");
        require(identity.home("/home/alice", 1, 1) == Status::ok &&
                    identity.home("/home/bob", 2, 2) == Status::ok &&
                    user.lookup("/home/alice")->mode == (mode_directory | 0700) &&
                    user.chmod("/home/alice", 0500) == Status::ok &&
                    identity.home("/home/alice", 1, 1) == Status::ok &&
                    user.lookup("/home/alice")->mode == (mode_directory | 0500) &&
                    identity.home("/home/alice", 2, 2) == Status::denied &&
                    user.home("/home/user", 1, 1) == Status::denied &&
                    user.chmod("/home/alice", 0700) == Status::ok,
                "idempotent private homes");
        const auto stage = identity.open("/etc/accounts.new", make);
        require(stage && stage->node.mode == (mode_regular | 0600) &&
                    identity.rename("/etc/accounts.new", "/etc/accounts") == Status::ok &&
                    identity.open("/etc/accounts.new", make) &&
                    identity.rename("/etc/accounts.new", "/etc/accounts") == Status::ok &&
                    identity.lookup("/etc/accounts")->uid == 0 &&
                    identity.lookup("/etc/./accounts") == std::unexpected(Status::denied) &&
                    identity.open("/home/alice/file", make) == std::unexpected(Status::denied) &&
                    identity.chmod("/etc/accounts", 0644) == Status::denied,
                "private rotation");
        auto root = disk.inode(root_inode);
        auto etc = disk.inode(*dir.lookup(*root, "etc"));
        auto account = identity.lookup("/etc/accounts");
        ++account->links;
        require(disk.save(*account) == Status::ok &&
                    dir.insert(*root, "alias", *account) == Status::ok &&
                    identity.open("/etc/accounts", fs::writable) ==
                        std::unexpected(Status::denied) &&
                    user.lookup("/alias") == std::unexpected(Status::denied) &&
                    dir.erase(*root, "alias") == Status::ok,
                "deny aliased private records");
        --account->links;
        auto indirect = disk.create(mode_symlink | 0777, 0, 0);
        const u8 target[] = "/home/alice";
        require(disk.save(*account) == Status::ok && indirect &&
                    disk.write(*indirect, 0, {target, sizeof(target) - 1}) == sizeof(target) - 1 &&
                    dir.insert(*etc, "accounts.new", *indirect) == Status::ok &&
                    identity.open("/etc/accounts.new", make) == std::unexpected(Status::denied) &&
                    dir.erase(*etc, "accounts.new") == Status::ok,
                "no redirects in maintenance");
        indirect->links = 0;
        require(disk.release(*indirect) == Status::ok, "retire fixture");
    }

    void paths() {
        for (const char *path : {"/tmp", "/boot", "/lost+found", "/etc", "/.orphans"}) {
            const auto alias = std::string("/home/./../") + path + "/..";
            require(user.lookup(path) == std::unexpected(Status::denied) &&
                        user.lookup(alias.c_str()) == std::unexpected(Status::denied) &&
                        user.symlink(path, "/redirect") == Status::ok &&
                        user.lookup("/redirect/..") == std::unexpected(Status::denied) &&
                        user.lookup("/redirect", false)->symlink() &&
                        user.remove("/redirect", FileOp::remove) == Status::ok,
                    "do not cross protected roots");
        }
        require(user.lookup("/../../.")->number == root_inode &&
                    user.lookup("/home/alice/..")->number == user.lookup("/home")->number &&
                    user.remove("/home", FileOp::rmdir) == Status::denied &&
                    user.chmod("/home/..", 0777) == Status::denied &&
                    user.rename("/home", "/retired") == Status::denied &&
                    user.mkdir("/new") == Status::ok &&
                    user.rename("/new", "/home") == Status::denied &&
                    user.remove("/new/.", FileOp::rmdir) == Status::denied &&
                    user.rename("/new/..", "/new/conflict") == Status::denied,
                "immutable roots and special names");
        require(guest.lookup("/home/alice/../bob") == std::unexpected(Status::denied) &&
                    guest.lookup("/home/alice/.") == std::unexpected(Status::denied) &&
                    guest.symlink("../alice/../bob", "/home/bob/alias") == Status::ok &&
                    guest.lookup("/home/bob/alias") == std::unexpected(Status::denied),
                "check search before parent traversal");
        require(
            user.symlink("../new/leaf", "/new/relative") == Status::ok &&
                user.open("/new/relative", make | fs::exclusive) ==
                    std::unexpected(Status::conflict) &&
                user.open("/new/relative", make)->created &&
                !user.open("/new/leaf", make)->created &&
                user.open("/new/leaf/", fs::readable) == std::unexpected(Status::not_directory) &&
                user.remove("/new/relative/", FileOp::remove) == Status::not_directory &&
                user.symlink("/new", "/absolute") == Status::ok &&
                user.lookup("/absolute//relative")->number == user.lookup("/new/leaf")->number &&
                user.lookup("/absolute/", false)->directory(),
            "dangling and intermediate links");
        char result[fs::max_path];
        const auto enter = [&](const char *path) {
            fs::Canonical directory(result, sizeof(result));
            return user.enter(path, directory);
        };
        require(enter("/new/../absolute//./") == Status::ok && equal(result, "/new") &&
                    user.symlink("/home/alice", "/new/home") == Status::ok &&
                    enter("/absolute/home/..") == Status::ok && equal(result, "/home") &&
                    enter("/new/relative") == Status::not_directory &&
                    user.remove("/new/home", FileOp::remove) == Status::ok,
                "checked physical working directory");
        require(user.symlink(".", "/hop") == Status::ok, "relative directory link");
        std::string hops;
        for (unsigned i = 0; i < 40; ++i)
            hops += "/hop";
        require(user.lookup(hops.c_str())->number == root_inode &&
                    user.lookup((hops + "/hop").c_str()) == std::unexpected(Status::loop),
                "allow exactly forty expansions");
        require(user.symlink("cycle", "/cycle") == Status::ok &&
                    user.lookup("/cycle") == std::unexpected(Status::loop) &&
                    user.lookup(("/" + std::string(256, 'a')).c_str()) ==
                        std::unexpected(Status::too_large) &&
                    user.symlink(std::string(4095, '/').c_str(), "/long") == Status::ok &&
                    user.lookup("/long/leaf") == std::unexpected(Status::too_large) &&
                    user.lookup("/long")->number == root_inode,
                "resolution bounds");
    }

    void rights() {
        require(user.mkdir("/group/", 0770) == Status::ok &&
                    user.chmod("/group", 02770) == Status::ok &&
                    guest.mkdir("/group/sub", 0770) == Status::ok,
                "group sharing");
        const auto sub = guest.lookup("/group/sub");
        const auto file = guest.open("/group/sub/file", fs::with_mode(make, 0066));
        require(sub && sub->gid == 1 && (sub->mode & 02000) && file && file->node.gid == 1 &&
                    guest.open("/group/sub/file", fs::readable) ==
                        std::unexpected(Status::denied) &&
                    user.open("/group/sub/file", fs::access_mask) &&
                    foreigner.lookup("/group/sub") == std::unexpected(Status::denied) &&
                    user.chmod("/group/sub/file", 0777) == Status::denied &&
                    guest.chmod("/group/sub/file", 04777) == Status::unsupported &&
                    user.link("/group/sub/file", "/link") == Status::denied,
                "class precedence, group inheritance and ownership");
        require(user.mkdir("/share") == Status::ok && user.chmod("/share", 01777) == Status::ok &&
                    guest.open("/share/b", make) && foreigner.open("/share/f", make) &&
                    guest.remove("/share/f", FileOp::remove) == Status::denied &&
                    guest.rename("/share/f", "/share/n") == Status::denied &&
                    guest.rename("/share/b", "/share/f") == Status::denied &&
                    user.remove("/share/f", FileOp::remove_any) == Status::ok &&
                    guest.remove("/share/b", FileOp::remove) == Status::ok,
                "sticky source and victim");
    }

    void moves() {
        require(user.mkdir("/a") == Status::ok && user.mkdir("/b") == Status::ok &&
                    user.mkdir("/a/child") == Status::ok &&
                    user.rename("/a", "/a/child/name") == Status::invalid &&
                    user.remove("/a", FileOp::rmdir) == Status::not_empty &&
                    user.rename("/a/child", "/b/child") == Status::ok &&
                    user.lookup("/b/child/..")->number == user.lookup("/b")->number &&
                    user.lookup("/b")->links == 3 && user.lookup("/a")->links == 2,
                "move subtree with parent link");
        require(user.mkdir("/a/victim") == Status::ok &&
                    user.rename("/b/child", "/a/victim") == Status::ok &&
                    user.lookup("/a")->links == 3 && user.lookup("/b")->links == 2 &&
                    user.mkdir("/a/new") == Status::ok &&
                    user.rename("/a/new", "/a/victim") == Status::ok &&
                    user.lookup("/a")->links == 3 &&
                    user.remove("/a/victim", FileOp::remove) == Status::is_directory &&
                    user.remove("/a/victim", FileOp::rmdir) == Status::ok,
                "replace directory in same and different parent");
        require(user.open("/a/file", make) && user.link("/a/file", "/b/file") == Status::ok &&
                    user.rename("/a/file", "/b/file") == Status::ok &&
                    user.lookup("/a/file")->links == 2 &&
                    user.remove("/a/file", FileOp::rmdir) == Status::not_directory &&
                    user.remove("/a/file", FileOp::remove) == Status::ok &&
                    user.lookup("/b/file")->links == 1,
                "same-inode rename keeps both names");

        for (bool replace : {false, true}) {
            const auto before = disk.free_inodes();
            auto victim = user.open("/a/held", make);
            auto pending = catalog.bind({}, Handle{1}, fs::readable);
            require(victim && pending, "hold old file");
            pending->publish(victim->node);
            const auto rc = replace ? user.rename("/b/file", "/a/held")
                                    : user.remove("/a/held", FileOp::remove);
            const auto old = catalog.access(lease);
            require(rc == Status::ok && old && old->number == victim->node.number &&
                        !catalog.visible_links(*old) &&
                        (replace ? user.lookup("/a/held")->number != old->number
                                 : user.lookup("/a/held") == std::unexpected(Status::missing)),
                    "open victim survives removal");
            auto root = disk.inode(root_inode);
            require(dir.insert(*root, "stale", *old) == Status::ok &&
                        user.lookup("/stale") == std::unexpected(Status::denied) &&
                        dir.erase(*root, "stale") == Status::ok,
                    "reject a stale alias of a retired name");
            lease = 0;
            require(catalog.collect() == Status::ok && disk.free_inodes() == before,
                    "retire only the hidden inode");
        }
    }

    void full() {
        // Fifteen 255-byte names occupy all but 112 bytes of a 4 KiB block.
        require(user.mkdir("/dense") == Status::ok, "new dense directory");
        const auto suffix = std::string(254, 'z');
        for (char c = 'a'; c <= 'o'; ++c) {
            const auto path = std::string("/dense/") + c + suffix;
            require(bool(user.open(path.c_str(), make)), "populate directory");
        }
        auto filler = user.open("/filler", make);
        require(bool(filler), "create filler");
        u8 data[4096]{};
        while (disk.free_blocks()) {
            const auto n = disk.write(filler->node, filler->node.size, {data, sizeof(data)});
            require(n == sizeof(data), "fill remaining blocks");
        }
        const auto before = disk.free_inodes();
        const auto last = "/dense/q" + suffix;
        require(user.open(last.c_str(), make) == std::unexpected(Status::limit) &&
                    user.mkdir("/cannot") == Status::limit &&
                    user.rename("/filler", last.c_str()) == Status::limit &&
                    user.lookup("/filler")->number == filler->node.number &&
                    user.lookup(last.c_str()) == std::unexpected(Status::missing) &&
                    disk.free_inodes() == before,
                "rollback when directory growth fails");
        require(user.remove("/filler", FileOp::remove) == Status::ok &&
                    user.rename(("/dense/a" + suffix).c_str(), last.c_str()) == Status::ok &&
                    user.lookup("/dense")->size == 8192,
                "reuse updated same-parent layout");
    }
};
} // namespace

namespace services::fs {
Status SectorIO::read(u64 lba, void *buffer, usize count) {
    require(lba + count <= sectors && count <= 8, "read range");
    return pread(*static_cast<int *>(context), buffer, count * 512, lba * 512) ==
                   ssize_t(count * 512)
               ? Status::ok
               : Status::fault;
}

Status SectorIO::write(u64 lba, const void *buffer, usize count) {
    require(lba + count <= sectors && count <= 8, "write range");
    return pwrite(*static_cast<int *>(context), buffer, count * 512, lba * 512) ==
                   ssize_t(count * 512)
               ? Status::ok
               : Status::fault;
}

Status SectorIO::flush() {
    return !fsync(*static_cast<int *>(context)) ? Status::ok : Status::fault;
}

Status Leases::bind(abi::ReplyToken, Handle, u64 key) {
    auto &live = *static_cast<u64 *>(context);
    require(!live && key, "one open lease at a time");
    live = key;
    return Status::ok;
}

Result<bool> Leases::live(u64 key) {
    return *static_cast<u64 *>(context) == key;
}
} // namespace services::fs

int main() {
    char path[] = "ext2-namespace-XXXXXX";
    const auto fd = mkstemp(path);
    const std::string seed = "mke2fs -q -F -t ext2 -O none,filetype,sparse_super,large_file "
                             "-m 0 -b 4096 -I 256 -E lazy_itable_init=0,root_owner=1:1 ";
    require(fd >= 0 && !std::system((seed + path + " 4M").c_str()), "format private image");
    Fixture volume(fd);
    volume.accounts();
    volume.paths();
    volume.rights();
    volume.moves();
    volume.full();
    require(volume.disk.sync() == Status::ok && !close(fd) &&
                !std::system((std::string("e2fsck -fn ") + path).c_str()),
            "clean checkpoint");
    require(!std::remove(path), "retire private volume");
    std::puts("ext2 namespace checks passed");
}
