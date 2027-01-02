#include "namespace.hpp"
#include "services/files/permissions.hpp"

namespace services::ext2 {
Status Namespace::link(const char *source, const char *destination) {
    if (maintenance_)
        return Status::denied;
    auto from = resolve(source, Final::entry);
    if (!from)
        return from.error();
    auto &node = from->node;
    if (!node.number)
        return Status::missing;
    if (node.directory() || node.uid != actor_.uid)
        return Status::denied;
    if (node.links == UINT16_MAX)
        return Status::limit;
    auto to = resolve(destination, Final::entry);
    if (!to)
        return to.error();
    if (to->node.number)
        return Status::conflict;
    if (to->trailing)
        return Status::not_directory;
    if (const auto rc = editable(*to); rc != Status::ok)
        return rc;
    if (const auto rc = dir_.insert(to->parent, to->name, node); rc != Status::ok)
        return rc;
    ++node.links;
    node.ctime = disk_.now();
    const auto rc = disk_.save(node);
    return rc == Status::ok ? rc : disk_.fail(rc);
}

Status Namespace::detachable(const Place &p) {
    if (!p.node.directory())
        return Status::ok;
    const auto empty = dir_.empty(p.node);
    if (!empty)
        return empty.error();
    if (!*empty)
        return Status::not_empty;
    if (p.node.links != 2 || p.parent.links < 3 || dir_.lookup(p.node, "..") != p.parent.number)
        return disk_.fail();
    return Status::ok;
}

// Stage a link for an open victim before changing its last visible name.
// After publication any failed metadata write must leave the volume dirty.
Status Namespace::detach(Place &p, const Inode *replacement) {
    auto &node = p.node;
    if (node.regular()) {
        if (const auto rc = catalog_.preserve(node); rc != Status::ok)
            return rc;
    }
    const auto rc =
        replacement ? dir_.replace(p.parent, p.name, *replacement) : dir_.erase(p.parent, p.name);
    if (rc != Status::ok) {
        if (node.regular() && disk_.status() == Status::ok) {
            if (const auto undo = catalog_.undo(node); undo != Status::ok)
                return disk_.fail(undo);
        }
        return rc;
    }
    node.links = node.directory() ? 0 : node.links - 1;
    node.ctime = disk_.now();
    const auto saved = node.links ? disk_.save(node) : disk_.release(node);
    return saved == Status::ok ? saved : disk_.fail(saved);
}

Status Namespace::remove(const char *path, FileOp op) {
    if (op != FileOp::remove && op != FileOp::rmdir && op != FileOp::remove_any)
        return Status::invalid;
    auto p = resolve(path, Final::entry);
    if (!p)
        return p.error();
    if (!p->node.number)
        return Status::missing;
    if (const auto rc = editable(*p); rc != Status::ok)
        return rc;
    if (op == FileOp::remove && p->node.directory())
        return Status::is_directory;
    if (op == FileOp::rmdir && !p->node.directory())
        return Status::not_directory;
    if (const auto rc = detachable(*p); rc != Status::ok)
        return rc;
    if (p->node.directory())
        --p->parent.links;
    return detach(*p, nullptr);
}

// Follow the actual parent links. A doubling checkpoint catches malformed
// parent loops without allocating a visited set or imposing a depth limit.
Status Namespace::ancestry(const Inode &source, Inode parent) {
    u32 checkpoint = parent.number;
    u64 period = 1, walked = 0;
    while (parent.number != root_inode) {
        if (source.number == parent.number)
            return Status::invalid;
        const auto up = dir_.lookup(parent, "..");
        if (!up || *up == checkpoint)
            return disk_.fail();
        const auto node = disk_.inode(*up);
        if (!node || !node->directory())
            return disk_.fail();
        parent = *node;
        if (++walked == period) {
            checkpoint = parent.number;
            walked = 0;
            period *= 2;
        }
    }
    return Status::ok;
}

Status Namespace::rename(const char *source, const char *destination) {
    auto from = resolve(source, Final::entry);
    if (!from)
        return from.error();
    auto &node = from->node;
    if (!node.number)
        return Status::missing;
    if (const auto rc = editable(*from); rc != Status::ok)
        return rc;
    auto to = resolve(destination, Final::entry);
    if (!to)
        return to.error();
    if (const auto rc = editable(*to); rc != Status::ok)
        return rc;
    const bool replace = to->node.number != 0;
    if (to->node.number == node.number)
        return Status::ok;
    if (replace && node.directory() != to->node.directory())
        return node.directory() ? Status::not_directory : Status::is_directory;
    if (to->trailing && !node.directory())
        return Status::not_directory;
    if (const auto rc = detachable(*to); rc != Status::ok)
        return rc;

    const bool cross = from->parent.number != to->parent.number;
    if (node.directory()) {
        if (cross) {
            if (!fs::permits(actor_, node.uid, node.gid, node.mode, 2))
                return Status::denied;
            if (const auto rc = ancestry(node, to->parent); rc != Status::ok)
                return rc;
            if (from->parent.links < 3 || dir_.lookup(node, "..") != from->parent.number)
                return disk_.fail();
            --from->parent.links;
            if (!replace) {
                if (to->parent.links == UINT16_MAX)
                    return Status::limit;
                ++to->parent.links;
            }
        } else if (replace) {
            --to->parent.links;
        }
    }

    // Only insertion can need another directory block. Publish it first so
    // a full device leaves the old name and its parent exactly as they were.
    const auto rc = replace ? detach(*to, &node) : dir_.insert(to->parent, to->name, node);
    if (rc != Status::ok)
        return rc;
    if (cross && node.directory()) {
        if (const auto moved = dir_.replace(node, "..", to->parent); moved != Status::ok)
            return disk_.fail(moved);
    } else {
        node.ctime = disk_.now();
        if (const auto saved = disk_.save(node); saved != Status::ok)
            return disk_.fail(saved);
    }
    // A same-directory insertion may have changed the block map.
    auto &parent = cross ? from->parent : to->parent;
    const auto erased = dir_.erase(parent, from->name);
    return erased == Status::ok ? erased : disk_.fail(erased);
}
} // namespace services::ext2
