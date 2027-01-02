#pragma once
#include "blocks.hpp"

namespace services::fs {
class Tree {
    Arena arena_;
    u64 identities_{}, orphans_{};
    Inode *root_{};

    explicit Tree(Backing memory) : arena_(memory) {}

    auto entries() {
        return Ordered<Inode, &Inode::id>(arena_.base(), identities_, offsetof(Inode, identity));
    }

    auto children(Inode &directory) {
        return Ordered<Inode, &Inode::name>(arena_.base(), directory.contents,
                                            offsetof(Inode, sibling));
    }

    bool insert(Inode &parent, Inode &item) {
        if (!children(parent).insert(item))
            return false;
        if (item.directory())
            ++parent.directories;
        return true;
    }

    void unlink(Inode &parent, Inode &item) {
        children(parent).erase(item);
        if (item.directory())
            --parent.directories;
    }

    bool valid(const Inode &item) const {
        const auto &r = item.record;
        if (r.id > arena_.super().serial || r.size >= name_size || r.name[r.size] ||
            r.owner.mode > (item.directory() ? 03777 : 0777) ||
            (r.id <= temporary && (r.parent != root || r.owner != builtin(r.id))))
            return false;
        if (item.directory()) {
            if (r.length || r.revision || r.floor)
                return false;
        } else if ((r.type != Type::file && r.type != Type::detached) || r.length > INT64_MAX ||
                   !r.floor || r.floor > r.revision || r.id <= temporary)
            return false;
        if (r.id == root)
            return r.size == 1 && r.name[0] == '/';
        const auto name = Name::component(r.name);
        if (!name || name->size != r.size || name->self() || name->up())
            return false;
        if (r.id == boot_directory)
            return equal(r.name, "boot");
        return r.id != temporary || equal(r.name, "tmp");
    }

    void retire(Inode &slot) {
        if (!slot.id()) {
            arena_.release(slot);
            return;
        }
        slot.orphan = orphans_;
        orphans_ = arena_.ref(&slot);
    }

    // Certify each parent edge once. A cycle cannot exhaust the stack,
    // even when the corrupt image describes a very deep directory.
    bool link(Inode &item) {
        if (&item == root_)
            return true;
        if (item.record.type == Type::detached) {
            retire(item);
            return true;
        }
        auto *cursor = &item;
        while (cursor->visit == Inode::Visit::fresh) {
            cursor->visit = Inode::Visit::pending;
            cursor = entries().find(cursor->record.parent);
            if (!cursor || !cursor->directory() || cursor->id() == boot_directory)
                return false;
        }
        if (cursor->visit != Inode::Visit::reached)
            return false;
        cursor = &item;
        while (cursor->visit == Inode::Visit::pending) {
            cursor->visit = Inode::Visit::reached;
            cursor = entries().find(cursor->record.parent);
        }
        return insert(*entries().find(item.record.parent), item);
    }

    bool restore(PageList &obsolete) {
        bool ok = true;
        arena_.visit([&](Page &page) {
            if (!ok || page.header.kind == Header::data)
                return;
            if (page.header.kind == Header::vacant)
                return obsolete.add(page);
            auto &slab = page.slab;
            slab.space = {};
            for (auto &item : slab.slots) {
                if (!item.id())
                    continue;
                item.contents = 0;
                item.directories = 0;
                item.visit = Inode::Visit::fresh;
                if (!valid(item) || !entries().insert(item)) {
                    ok = false;
                    return;
                }
                slab.space.occupied |= u64{1} << (&item - slab.slots);
            }
            if (slab.space.occupied)
                arena_.admit(page);
            else
                obsolete.add(page);
        });
        root_ = entries().find(root);
        if (!ok || !root_ || !entries().find(boot_directory) || !entries().find(temporary))
            return false;
        root_->visit = Inode::Visit::reached;
        entries().visit([&](Inode &item) { ok = ok && link(item); });
        arena_.visit([&](Page &page) {
            if (!ok || page.header.kind != Header::data)
                return;
            const auto &block = page.data.block;
            if (!block.owner || block.owner > arena_.super().serial || !block.revision ||
                block.number > INT64_MAX / block_size) {
                ok = false;
                return;
            }
            if (auto *item = entries().find(block.owner))
                ok = Blocks(arena_, *item).recover(page, obsolete);
            else
                obsolete.add(page);
        });
        return ok;
    }

    // Namespace visibility and last-close reclamation have different
    // lifetimes. A directory can be retired immediately. A file keeps
    // identity and blocks until no client holds its lease.
    void withdraw(Inode &parent, Inode &item) {
        unlink(parent, item);
        if (item.directory())
            entries().erase(item);
    }

  public:
    Tree(const Tree &) = delete;
    Tree(Tree &&) = default;

    [[nodiscard]] static Result<Tree> attach(Backing memory) {
        Tree tree(memory);
        if (auto status = tree.arena_.attach(); status != Status::ok)
            return std::unexpected(status);
        PageList obsolete(tree.arena_);
        if (!tree.arena_.replay([&] { return tree.restore(obsolete); }))
            return std::unexpected(Status::invalid);
        obsolete.discard();
        tree.entries().visit([&](Inode &item) {
            if (!item.directory())
                Blocks(tree.arena_, item).trim();
        });
        return tree;
    }

    Inode &top() const { return *root_; }

    Inode *find(u64 id) { return entries().find(id); }

    Inode *child(Inode &parent, Name name) { return children(parent).find(name); }

    Inode *next(Inode &parent, u64 cursor) { return children(parent).nth(cursor); }

    u64 detached() const { return orphans_; }

    u64 allocated(const Inode &file) const {
        return file.contents ? arena_.at<Page>(file.contents).data.block.order.count : 0;
    }

    void chmod(Inode &item, u16 mode) {
        auto next = item.record;
        next.owner.mode = mode;
        arena_.commit(item, next);
    }

    void collect(auto in_use, u64 stop = 0) {
        auto *position = &orphans_;
        while (*position && *position != stop) {
            auto &file = arena_.at<Inode>(*position);
            if (in_use(file.id())) {
                position = &file.orphan;
                continue;
            }
            *position = file.orphan;
            entries().erase(file);
            file.record.clear();
            Blocks(arena_, file).clear();
            arena_.release(file);
        }
    }

    Status create(Inode &parent, Name name, Type type, Owner owner, Bytes bytes, auto bind) {
        auto &serial = arena_.super().serial;
        if (serial == FileKey::last)
            return Status::limit;
        auto reserved = arena_.reserve();
        if (!reserved)
            return reserved.error();
        auto &slot = **reserved;
        ScopeExit rollback{[&] { arena_.release(slot); }};
        // Reserve the identity before the bind. Even a crash before the
        // record commit must not let this handle designate a later file.
        const auto id = serial + 1;
        __atomic_store_n(&serial, id, __ATOMIC_RELEASE);
        Record candidate{id, parent.id(), 0, 0, 0, owner, type, u8(name.size), {}};
        memcpy(candidate.name, name.data, name.size);
        if (const auto rc = bind(id); rc != Status::ok)
            return rc;
        if (type == Type::file) {
            auto result = Blocks(arena_, slot).write(candidate, 0, bytes, Write::replace);
            if (!result)
                return result.error();
        } else {
            arena_.commit(slot, candidate);
        }
        rollback.release();
        if (!entries().insert(slot) || !insert(parent, slot))
            __builtin_trap();
        return Status::ok;
    }

    Status create(Inode &parent, Name name, Type type, Owner owner, Bytes bytes) {
        return create(parent, name, type, owner, bytes, [](u64) { return Status::ok; });
    }

    Status erase(Inode &parent, Inode &item, Type type) {
        if (item.record.type != type)
            return type == Type::directory ? Status::not_directory : Status::is_directory;
        if (item.directory() && item.contents)
            return Status::not_empty;
        withdraw(parent, item);
        item.record.remove();
        retire(item);
        return Status::ok;
    }

    Status rename(Inode &from, Inode &item, Inode &parent, Name name, Inode *victim) {
        if (&item == victim)
            return Status::ok;
        if (item.directory()) {
            for (auto *p = &parent; p != root_; p = find(p->record.parent))
                if (p == &item)
                    return Status::invalid;
        }
        if (victim) {
            if (item.directory() != victim->directory())
                return item.directory() ? Status::not_directory : Status::is_directory;
            if (victim->directory() && victim->contents)
                return Status::not_empty;
            withdraw(parent, *victim);
        }
        unlink(from, item);
        auto next = item.record;
        next.parent = parent.id();
        next.size = name.size;
        memcpy(next.name, name.data, name.size);
        next.name[name.size] = 0;
        arena_.commit(item, next, victim);
        if (!insert(parent, item))
            __builtin_trap();
        if (victim)
            retire(*victim);
        return Status::ok;
    }

    usize read(Inode &file, usize offset, u8 *out, usize size) {
        return Blocks(arena_, file).read(offset, out, size);
    }

    Result<Written> write(Inode &file, usize offset, Bytes bytes, Write mode) {
        if (file.directory())
            return std::unexpected(Status::is_directory);
        return Blocks(arena_, file).write(file.record, offset, bytes, mode);
    }
};
} // namespace services::fs
