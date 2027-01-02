#include "namespace.hpp"
#include "client/credentials.hpp"
#include "services/files/owner.hpp"
#include "services/files/paths.hpp"
#include "services/files/permissions.hpp"
#include "services/files/transfer.hpp"

namespace services::ext2 {
namespace {
struct Written {
    usize count;
    u64 offset;
};

class Files {
    Disk &disk_;
    Catalog catalog_;
    identity::Sessions sessions_;

    Message attributes(const Inode &node) {
        Message result{};
        fs::describe(result, {.inode = node.number,
                              .size = node.size,
                              .blocks = node.sectors,
                              .uid = node.uid,
                              .gid = node.gid,
                              .mode = node.mode,
                              .links = catalog_.visible_links(node),
                              .atime = node.atime,
                              .mtime = node.mtime,
                              .ctime = node.ctime,
                              .block_size = disk_.block_size()});
        return result;
    }

    Result<Message> list(const identity::Credentials &caller, const Inode &dir, u64 cursor,
                         Buffer buffer) {
        if (!dir.directory())
            return std::unexpected(Status::not_directory);
        if (!fs::permits(caller, dir.uid, dir.gid, dir.mode, 5))
            return std::unexpected(Status::denied);
        Directory entries(disk_);
        for (;;) {
            auto item = entries.next(dir, cursor);
            if (!item) {
                if (item.error() == Status::missing)
                    return Message{};
                return std::unexpected(item.error());
            }
            if (equal(item->name, ".") || equal(item->name, "..") ||
                item->number == catalog_.private_inode())
                continue;
            auto node = disk_.inode(item->number);
            if (!node)
                return std::unexpected(node.error());
            if (!node->uid && !(dir.number == root_inode && node->directory() &&
                                (equal(item->name, "home") || equal(item->name, "tmp") ||
                                 equal(item->name, "boot"))))
                continue;
            if (node->regular() && !catalog_.visible_links(*node))
                continue;
            return fs::listed(item->name, cursor, node->size, node->directory(), buffer);
        }
    }

    Result<Message> read(const Inode &node, u64 offset, Buffer output = {}) {
        Message reply{};
        const auto external = output.data != nullptr;
        const auto bytes = disk_.read(node, offset, external ? output.data : reply.text,
                                      external ? output.size : sizeof(reply.text));
        if (!bytes)
            return std::unexpected(bytes.error());
        reply.args[0] = *bytes;
        reply.length = external ? 0 : *bytes;
        return reply;
    }

    Result<Message> open(Namespace &space, const Event &event, const char *path) {
        const auto options = event.message.args[1];
        if (!fs::valid_open(options))
            return std::unexpected(Status::invalid);
        // Reserve and bind the caller's provisional slot before an edit.
        // Only publish a grant for a fully authorized, committed inode.
        auto pending =
            catalog_.bind(event.token(), Handle{event.message.args[0]}, options & fs::access_mask);
        if (!pending)
            return std::unexpected(pending.error());
        auto file = space.open(path, options);
        if (!file)
            return std::unexpected(file.error());
        if ((options & fs::truncate) && !file->created) {
            if (const auto rc = disk_.truncate(file->node, 0); rc != Status::ok)
                return std::unexpected(rc);
        }
        pending->publish(file->node);
        return fs::opened({file->node.number, file->node.size, u16(file->node.mode & 0777)});
    }

    Result<Message> named(const Event &event, const identity::Credentials &actor, bool maintenance,
                          Buffer buffer) {
        const auto &call = event.message;
        const auto op = FileOp(call.op);
        fs::Paths paths;
        if (const auto rc = paths.decode(call, buffer); rc != Status::ok)
            return std::unexpected(rc);
        const auto *path = paths.first;
        Namespace space(disk_, catalog_, actor, maintenance);
        if (maintenance && op == FileOp::open) {
            constexpr auto write = fs::with_mode(fs::writable | fs::create | fs::truncate, 0600);
            if (!((equal(path, identity::published) && call.args[1] == fs::readable) ||
                  (equal(path, identity::staged) && call.args[1] == write)))
                return std::unexpected(Status::denied);
        }
        if (maintenance && op == FileOp::rename) {
            if (!equal(path, identity::staged) || !equal(paths.second, identity::published))
                return std::unexpected(Status::denied);
            if (const auto rc = catalog_.collect(); rc != Status::ok)
                return std::unexpected(rc);
            auto staged = space.lookup(path);
            if (!staged)
                return std::unexpected(staged.error());
            if (catalog_.opened(*staged))
                return std::unexpected(Status::busy);
            // No issuer, including a replacement, can observe the new
            // directory entry between the rename and its checkpoint.
            if (const auto rc = sync(); rc != Status::ok)
                return std::unexpected(rc);
            if (const auto rc = space.rename(path, paths.second); rc != Status::ok)
                return std::unexpected(rc);
            return fs::edited(sync());
        }
        switch (op) {
        case FileOp::open:
            return open(space, event, path);
        case FileOp::enter: {
            // A single path leaves the second slot free for the result.
            fs::Canonical directory(paths.copy + fs::max_path, fs::max_path);
            if (const auto rc = space.enter(path, directory); rc != Status::ok)
                return std::unexpected(rc);
            return fs::listed(directory.path(), 0, 0, true, buffer);
        }
        case FileOp::home:
            if (!maintenance || call.args[0] > UINT32_MAX || call.args[1] > UINT32_MAX)
                return std::unexpected(Status::denied);
            return fs::edited(space.home(path, u32(call.args[0]), u32(call.args[1])));
        case FileOp::create:
        case FileOp::write:
        case FileOp::append: {
            if (!fs::valid_mode(call.args[0]))
                return std::unexpected(Status::invalid);
            auto file = space.open(path, fs::create | fs::writable | call.args[0]);
            if (!file)
                return std::unexpected(file.error());
            auto &node = file->node;
            if (op == FileOp::create)
                return Message{};
            if (op == FileOp::write && !file->created) {
                if (auto rc = disk_.truncate(node, 0); rc != Status::ok)
                    return std::unexpected(rc);
            }
            auto bytes = disk_.write(node, node.size, paths.bytes);
            if (!bytes)
                return std::unexpected(bytes.error());
            return Message{};
        }
        case FileOp::chmod:
            return fs::edited(space.chmod(path, call.args[0]));
        case FileOp::mkdir:
            if (!fs::valid_mode(call.args[0]))
                return std::unexpected(Status::invalid);
            return fs::edited(space.mkdir(path, fs::mode(call.args[0], 0755)));
        case FileOp::rename:
            return fs::edited(space.rename(path, paths.second));
        case FileOp::link:
            return fs::edited(space.link(path, paths.second));
        case FileOp::symlink:
            return fs::edited(space.symlink(path, paths.second));
        case FileOp::remove:
        case FileOp::remove_any:
        case FileOp::rmdir:
            return fs::edited(space.remove(path, op));
        default:
            break;
        }
        auto node = space.lookup(path, op != FileOp::lstat && op != FileOp::readlink);
        if (!node)
            return std::unexpected(node.error());
        switch (op) {
        case FileOp::stat: {
            Message reply{};
            reply.args[0] = node->directory();
            reply.args[1] = node->size;
            return reply;
        }
        case FileOp::attributes:
        case FileOp::lstat:
            return attributes(*node);
        case FileOp::list:
            return list(actor, *node, call.args[0], buffer);
        case FileOp::readlink:
            if (!node->symlink())
                return std::unexpected(Status::invalid);
            if (node->size > (buffer.data ? buffer.size : abi::max_text))
                return std::unexpected(Status::too_large);
            return read(*node, 0, buffer);
        case FileOp::read:
            if (!node->regular())
                return std::unexpected(Status::is_directory);
            if (!fs::permits(actor, node->uid, node->gid, node->mode, 4))
                return std::unexpected(Status::denied);
            return read(*node, call.args[0]);
        default:
            return std::unexpected(Status::unsupported);
        }
    }

  public:
    Files(Disk &disk, fs::Backing backing) : disk_(disk), catalog_(disk, backing) {}

    Status attach() {
        if (auto rc = sessions_.open(); rc != Status::ok)
            return rc;
        if (!sessions_.enabled())
            return Status::denied;
        return catalog_.attach();
    }

    Status sync() { return disk_.sync(); }

    Status collect() {
        const bool dirty = disk_.dirty();
        const auto rc = catalog_.collect();
        if (rc != Status::ok || dirty || !disk_.dirty())
            return rc;
        // A final lease can disappear after the last client checkpoint.
        return sync();
    }

    Result<u64> extent(u64 key) {
        return catalog_.access(key).transform([](const Inode &node) { return node.size; });
    }

    Result<usize> read_at(u64 key, u64 offset, u8 *out, usize count) {
        auto node = catalog_.access(key, fs::readable);
        if (!node)
            return std::unexpected(node.error());
        return disk_.read(*node, offset, out, count);
    }

    Result<Written> write_at(u64 key, u64 offset, Bytes data, bool append) {
        auto node = catalog_.access(key, fs::writable);
        if (!node)
            return std::unexpected(node.error());
        if (append)
            offset = node->size;
        return disk_.write(*node, offset, data).transform([offset](usize count) {
            return Written{count, offset};
        });
    }

    Result<Message> serve(const Event &event) {
        const auto &call = event.message;
        const auto op = FileOp(call.op);
        if (fs::by_handle(op) || fs::lease_control(op)) {
            const auto key = lease_key(event.token(), Handle{call.args[0]});
            if (!key)
                return std::unexpected(key.error());
            if (!fs::lease_control(op))
                return fs::transfer_request(*this, *key, event);
            if (!fs::valid_lease_control(call, event.memory))
                return std::unexpected(Status::invalid);
            auto node = catalog_.access(*key, op == FileOp::clear ? fs::writable : 0);
            if (!node)
                return std::unexpected(node.error());
            if (op == FileOp::clear)
                return fs::edited(disk_.truncate(*node, 0));
            return attributes(*node);
        }
        const bool maintenance = event.badge == u32(Badge::accounts);
        if (op == FileOp::volume) {
            // Capacity and mount health are public to holders of the root
            // send grant, including the pre-login recovery console.
            if (event.memory || call.length)
                return std::unexpected(Status::invalid);
            Message info{};
            info.args[0] = disk_.read_only();
            info.args[1] = disk_.dirty();
            info.args[2] = disk_.free_blocks();
            info.args[3] = disk_.free_inodes();
            return info;
        }
        if (op == FileOp::sync) {
            if (event.memory || call.length)
                return std::unexpected(Status::invalid);
            if (!maintenance && event.badge != u32(Badge::control) &&
                !sessions_.resolve(event.token()))
                return std::unexpected(Status::denied);
            return fs::edited(sync());
        }
        identity::Credentials caller{.uid = 0, .gid = 0};
        if (maintenance) {
            if (disk_.read_only())
                return std::unexpected(Status::read_only);
            if (op != FileOp::open && op != FileOp::home && op != FileOp::rename)
                return std::unexpected(Status::denied);
            // Open binds a provisional lease. Other maintenance requests
            // must also have a live sender when admitted for mutation.
            if (op != FileOp::open) {
                if (const auto live = request_subject(event.token()); !live)
                    return std::unexpected(live.error());
            }
        } else {
            auto actor = sessions_.resolve(event.token());
            if (!actor)
                return std::unexpected(actor.error());
            caller = *actor;
        }
        auto names = fs::map_names(event);
        if (!names)
            return std::unexpected(names.error());
        return named(event, caller, maintenance, {names->data<char>(), names->size()});
    }
};

int run(fs::Transport &wire, fs::SectorIO &io, fs::Backing backing) {
    Disk disk(io);
    Files files(disk, backing);
    return fs::run_owner(wire, disk, files,
                         [](Files &owner, const Event &e) { return owner.serve(e); });
}
} // namespace
} // namespace services::ext2

int app_main(const xc::abi::Startup &) {
    return services::fs::with_disk(services::ext2::run);
}
