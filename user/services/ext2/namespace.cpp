#include "namespace.hpp"
#include "services/files/permissions.hpp"
#include <xc/ownership.hpp>
#include <xc/text.hpp>

namespace services::ext2 {
namespace {
bool account(const char *path) {
    return equal(path, identity::published) || equal(path, identity::staged);
}

bool home_path(const char *path) {
    for (const char *p = "/home/"; *p; ++p)
        if (*path++ != *p)
            return false;
    return identity::valid_name(path);
}

bool login_id(u32 id) {
    return id && id != identity::anonymous;
}

bool reserved(const char *name) {
    return equal(name, ".orphans") || equal(name, "tmp") || equal(name, "boot") ||
           equal(name, "lost+found") || equal(name, "etc");
}

bool owned_directory(const Inode &node, u16 mode) {
    return !node.uid && !node.gid && node.mode == (mode_directory | mode);
}
} // namespace

Result<Namespace::Place> Namespace::resolve(const char *path, Final final,
                                            fs::Canonical *directory) {
    if (!path || *path != '/')
        return std::unexpected(Status::invalid);
    if (maintenance_) {
        if (actor_.uid || actor_.gid || !(final == Final::home ? home_path(path) : account(path)))
            return std::unexpected(Status::denied);
    } else if (!actor_.subject || !login_id(actor_.uid) || !login_id(actor_.gid) ||
               final == Final::home) {
        return std::unexpected(Status::denied);
    }

    char work[fs::max_path];
    if (!copy_string(work, sizeof(work), path))
        return std::unexpected(Status::too_large);
    const auto root = disk_.inode(root_inode);
    if (!root)
        return std::unexpected(root.error());

    Place out{*root, {}};
    unsigned expansions = 0;
    const char *next = work;
    for (;;) {
        auto &parent = out.parent;
        if (!parent.directory())
            return std::unexpected(Status::not_directory);
        while (*next == '/')
            ++next;
        if (!*next) {
            out.name[0] = 0;
            out.node = parent;
            return out;
        }
        if (!fs::permits(actor_, parent.uid, parent.gid, parent.mode, 1))
            return std::unexpected(Status::denied);

        const auto *begin = next;
        while (*next && *next != '/')
            ++next;
        const usize n = next - begin;
        if (n >= sizeof(out.name))
            return std::unexpected(Status::too_large);
        memcpy(out.name, begin, n);
        out.name[n] = 0;
        const auto *suffix = next;
        while (*next == '/')
            ++next;
        const bool last = !*next;
        out.trailing = last && suffix != next;
        const bool at_root = parent.number == root_inode;
        if (at_root && !maintenance_ && reserved(out.name))
            return std::unexpected(Status::denied);

        // Even '.' and '..' require search permission on the directory
        // being left. Never normalize a path ahead of its permission checks.
        const bool self = equal(out.name, ".");
        const bool up = equal(out.name, "..");
        if (self || (up && at_root)) {
            out.node = parent;
        } else {
            const auto number = dir_.lookup(parent, out.name);
            if (!number) {
                if (number.error() != Status::missing || !last || up)
                    return std::unexpected(number.error());
                out.node = {};
                return out;
            }
            if (*number == catalog_.private_inode())
                return std::unexpected(Status::denied);
            const auto child = disk_.inode(*number);
            if (!child)
                return std::unexpected(child.error() == Status::missing ? disk_.fail()
                                                                        : child.error());
            out.node = *child;
        }
        const auto &node = out.node;
        if (!node.links || (up && !node.directory()))
            return std::unexpected(disk_.fail());
        if (node.regular() && !catalog_.visible_links(node))
            return std::unexpected(Status::denied);

        if (maintenance_) {
            // Identity writes address exactly one preprovisioned directory.
            // Reject links and foreign records before any operation on them.
            const bool home = final == Final::home;
            if (!last && !owned_directory(node, home ? 0755 : 0700))
                return std::unexpected(Status::denied);
            if (last && !home &&
                (node.uid || node.gid || node.mode != (mode_regular | 0600) || node.links != 1))
                return std::unexpected(Status::denied);
        } else {
            // The only root-owned directory in the login namespace is
            // /home. Check its identity when reached through a parent link.
            const bool home = at_root && equal(out.name, "home");
            if (home || !node.uid) {
                if (!owned_directory(node, 0755))
                    return std::unexpected(Status::denied);
                if (!home && (!(self || up) || dir_.lookup(*root, "home") != node.number))
                    return std::unexpected(Status::denied);
            }
        }

        if (node.symlink() &&
            (!last || final == Final::follow || (out.trailing && final == Final::inspect))) {
            if (maintenance_)
                return std::unexpected(Status::denied);
            if (++expansions > 40)
                return std::unexpected(Status::loop);
            const usize rest = length(suffix) + 1;
            if (!node.size)
                return std::unexpected(Status::bad_image);
            if (node.size > sizeof(work) - rest)
                return std::unexpected(Status::too_large);
            memmove(work + node.size, suffix, rest);
            const auto bytes = disk_.read(node, 0, work, node.size);
            if (!bytes)
                return std::unexpected(bytes.error());
            if (*bytes != node.size || length(work) < node.size)
                return std::unexpected(disk_.fail());
            if (*work == '/') {
                parent = *root;
                if (directory)
                    directory->reset();
            }
            next = work;
            continue;
        }
        if (directory && !self) {
            if (up)
                directory->up();
            else if (!directory->append(out.name, n))
                return std::unexpected(Status::too_large);
        }
        if (last) {
            if (out.trailing && !node.directory())
                return std::unexpected(Status::not_directory);
            return out;
        }
        parent = node;
    }
}

Result<Inode> Namespace::lookup(const char *absolute, bool follow) {
    const auto found = resolve(absolute, follow ? Final::follow : Final::inspect);
    if (!found)
        return std::unexpected(found.error());
    if (!found->node.number)
        return std::unexpected(Status::missing);
    return found->node;
}

Status Namespace::enter(const char *path, fs::Canonical &directory) {
    const auto place = resolve(path, Final::follow, &directory);
    if (!place)
        return place.error();
    const auto &node = place->node;
    if (!node.number)
        return Status::missing;
    if (!node.directory())
        return Status::not_directory;
    return fs::permits(actor_, node.uid, node.gid, node.mode, 1) ? Status::ok : Status::denied;
}

Status Namespace::editable(const Place &p) const {
    if (!*p.name || p.node.number == root_inode || equal(p.name, ".") || equal(p.name, "..") ||
        (p.parent.number == root_inode && equal(p.name, "home")))
        return Status::denied;
    if (!fs::permits(actor_, p.parent.uid, p.parent.gid, p.parent.mode, 3) ||
        (p.node.number && !fs::removable(actor_, p.parent.uid, p.parent.mode, p.node.uid)))
        return Status::denied;
    return disk_.read_only() ? Status::read_only : Status::ok;
}

Result<Inode> Namespace::create(Place &p, u16 mode, u32 uid, u32 gid, Bytes target) {
    if (p.node.number)
        return std::unexpected(Status::conflict);
    if (const auto rc = editable(p); rc != Status::ok)
        return std::unexpected(rc);
    const bool directory = (mode & mode_type) == mode_directory;
    if (p.trailing && !directory)
        return std::unexpected(Status::not_directory);
    if (directory && p.parent.links == UINT16_MAX)
        return std::unexpected(Status::limit);
    if (p.parent.mode & 02000) {
        gid = p.parent.gid;
        if (directory)
            mode |= 02000;
    }
    auto node = disk_.create(mode, uid, gid, p.parent.number);
    if (!node)
        return std::unexpected(node.error());
    ScopeExit rollback([&] {
        if (disk_.status() != Status::ok)
            return;
        node->links = 0;
        if (const auto rc = disk_.release(*node); rc != Status::ok)
            disk_.fail(rc);
    });
    if (directory) {
        ++node->links;
        ++p.parent.links;
        if (const auto rc = dir_.initialize(*node, p.parent); rc != Status::ok)
            return std::unexpected(rc);
    } else if (node->symlink()) {
        const auto written = disk_.write(*node, 0, target);
        if (!written)
            return std::unexpected(written.error());
        if (*written != target.size)
            return std::unexpected(disk_.fail());
    }
    if (const auto rc = dir_.insert(p.parent, p.name, *node); rc != Status::ok)
        return std::unexpected(rc);
    rollback.release();
    return *node;
}

Result<Opened> Namespace::open(const char *path, u64 options) {
    if (!fs::valid_open(options))
        return std::unexpected(Status::invalid);
    const auto flags = fs::flags(options);
    auto p = resolve(path, flags & fs::exclusive ? Final::entry : Final::follow);
    if (!p)
        return std::unexpected(p.error());
    const auto &node = p->node;
    if (!node.number) {
        if (!(flags & fs::create))
            return std::unexpected(Status::missing);
        const auto mode = maintenance_ ? 0600 : fs::mode(options, 0644);
        const auto fresh = create(*p, mode_regular | mode, actor_.uid, actor_.gid);
        if (!fresh)
            return std::unexpected(fresh.error());
        return Opened{*fresh, true};
    }
    if (flags & fs::exclusive)
        return std::unexpected(Status::conflict);
    if (!node.regular())
        return std::unexpected(Status::is_directory);
    const unsigned access = (flags & fs::readable ? 4 : 0) | (flags & fs::writable ? 2 : 0);
    if (!fs::permits(actor_, node.uid, node.gid, node.mode, access))
        return std::unexpected(Status::denied);
    if ((flags & fs::writable) && disk_.read_only())
        return std::unexpected(Status::read_only);
    return Opened{node, false};
}

Status Namespace::mkdir(const char *path, u16 requested) {
    if (maintenance_)
        return Status::denied;
    if (requested & ~0777)
        return Status::unsupported;
    auto p = resolve(path, Final::entry);
    if (!p)
        return p.error();
    const auto node = create(*p, mode_directory | requested, actor_.uid, actor_.gid);
    return node ? Status::ok : node.error();
}

Status Namespace::home(const char *absolute, u32 uid, u32 gid) {
    if (!login_id(uid) || !login_id(gid))
        return Status::denied;
    auto p = resolve(absolute, Final::home);
    if (!p)
        return p.error();
    const auto &node = p->node;
    if (node.number)
        return node.directory() && node.uid == uid && node.gid == gid ? Status::ok : Status::denied;
    const auto fresh = create(*p, mode_directory | 0700, uid, gid);
    return fresh ? Status::ok : fresh.error();
}

Status Namespace::chmod(const char *path, u64 requested) {
    if (maintenance_)
        return Status::denied;
    auto node = lookup(path);
    if (!node)
        return node.error();
    if (node->number == root_inode)
        return Status::denied;
    const auto rc = fs::change_mode(actor_, node->uid, node->gid, node->directory(), requested);
    if (rc != Status::ok)
        return rc;
    node->mode = (node->mode & mode_type) | requested;
    node->ctime = disk_.now();
    return disk_.save(*node);
}

Status Namespace::symlink(const char *target, const char *destination) {
    if (maintenance_)
        return Status::denied;
    if (!target || !*target)
        return Status::invalid;
    usize size = 0;
    while (size < disk_.block_size() && target[size])
        ++size;
    if (size == disk_.block_size())
        return Status::too_large;
    auto p = resolve(destination, Final::entry);
    if (!p)
        return p.error();
    const auto node = create(*p, mode_symlink | 0777, actor_.uid, actor_.gid,
                             {reinterpret_cast<const u8 *>(target), size});
    return node ? Status::ok : node.error();
}
} // namespace services::ext2
