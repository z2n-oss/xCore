#pragma once
#include "store.hpp"
#include "services/files/canonical.hpp"
#include "services/files/permissions.hpp"
#include <xc/boot/archive.hpp>
#include <optional>

namespace services::fs {
static_assert(sizeof(boot::Entry::name) == name_size);

// Borrowed metadata is valid until the next mutation. File bytes may
// span arbitrary sparse blocks and are copied directly into the request.
struct View {
    Name name;
    Type type;
    usize length;
};

class FileSystem {
    Tree &tree_;
    const boot::Archive &archive_;
    const identity::Credentials &caller_;

    static constexpr unsigned search = 1, modify = 2, read_data = 4;

    bool allows(const Inode &item, unsigned access) const {
        const auto &owner = item.record.owner;
        return permits(caller_, owner.uid, owner.gid, owner.mode, access);
    }

    Owner inherit(const Inode &parent, Type type, u16 mode) const {
        const auto &owner = parent.record.owner;
        if (!(owner.mode & 02000))
            return {caller_.uid, caller_.gid, mode};
        return {caller_.uid, owner.gid, u16(mode | (type == Type::directory ? 02000 : 0))};
    }

    struct Location {
        Inode *parent, *item;
        Name name;
        i64 index{-1};
        bool trailing{};

        bool archived() const { return parent->id() == boot_directory; }

        bool exists() const { return archived() ? index >= 0 : item != nullptr; }

        bool protected_entry() const {
            return !name.size || archived() || (item && item->id() <= temporary);
        }
    };

    bool may_change(const Location &at) const {
        const auto &parent = at.parent->record.owner;
        return allows(*at.parent, modify) &&
               (!at.item || removable(caller_, parent.uid, parent.mode, at.item->record.owner.uid));
    }

    Result<Location> resolve(const char *path, Canonical *directory = nullptr) const {
        if (path[0] != '/')
            return std::unexpected(Status::invalid);
        auto *parent = &tree_.top();
        auto *start = path;
        while (*start == '/')
            ++start;
        while (*start) {
            if (!allows(*parent, search))
                return std::unexpected(Status::denied);
            const auto name = Name::component(start);
            if (!name)
                return std::unexpected(name.error());
            start += name->size;
            const bool slash = *start == '/';
            while (*start == '/')
                ++start;
            if (name->self())
                continue;
            if (name->up()) {
                parent = tree_.find(parent->record.parent);
                if (!parent || !parent->directory())
                    return std::unexpected(Status::bad_image);
                if (directory)
                    directory->up();
                continue;
            }
            Location at{parent, nullptr, *name};
            if (at.archived())
                at.index = archive_.find(name->data, name->size);
            else
                at.item = tree_.child(*parent, *name);
            if (slash && at.exists() && (at.archived() || !at.item->directory()))
                return std::unexpected(Status::not_directory);
            if (directory && !directory->append(name->data, name->size))
                return std::unexpected(Status::too_large);
            if (!*start) {
                at.trailing = slash;
                return at;
            }
            if (!at.exists())
                return std::unexpected(Status::missing);
            parent = at.item;
        }
        // Root and terminal dot components resolve to existing directories.
        // They never name an editable child in their parent.
        return Location{&tree_.top(), parent, {}};
    }

    Status may_add(const Location &at, Type type) const {
        if (at.archived())
            return Status::read_only;
        if (at.trailing && type != Type::directory)
            return Status::not_directory;
        return allows(*at.parent, modify) ? Status::ok : Status::denied;
    }

    Result<Location> editable(const char *path) const {
        auto at = resolve(path);
        if (at && at->protected_entry())
            return std::unexpected(Status::read_only);
        return at;
    }

    static View view(Inode &slot) { return {slot.name(), slot.record.type, slot.record.length}; }

    Result<View> boot_view(u32 index) const {
        const auto item = archive_.entry(index);
        if (!item.name)
            return std::unexpected(Status::bad_image);
        return View{{item.name, item.length}, Type::file, item.bytes.size};
    }

    Result<Metadata> attributes(const Inode &item) const {
        const auto &row = item.record;
        const auto directory = item.directory();
        const u64 links = directory ? 2 + item.directories : u64(row.type != Type::detached);
        if (links > ~u32{})
            return std::unexpected(Status::too_large);
        return Metadata{.inode = item.id(),
                        .size = row.length,
                        .blocks = directory ? 0 : tree_.allocated(item) * (page_size / 512),
                        .uid = row.owner.uid,
                        .gid = row.owner.gid,
                        .mode = u32((directory ? 0040000 : 0100000) | row.owner.mode),
                        .links = u32(links),
                        .block_size = block_size};
    }

    Result<Metadata> boot_attributes(u32 index) const {
        const auto entry = boot_view(index);
        if (!entry)
            return std::unexpected(entry.error());
        // Archive IDs live above all possible retained RAM identities.
        return Metadata{.inode = FileKey::last + 1 + index,
                        .size = entry->length,
                        .blocks = align_up(entry->length, 512) / 512,
                        .mode = 0100444,
                        .links = 1,
                        .block_size = page_size};
    }

    Result<usize> read_boot(u32 index, usize offset, u8 *out, usize size) const {
        const auto item = archive_.entry(index);
        if (!item.name)
            return std::unexpected(Status::bad_image);
        if (offset >= item.bytes.size)
            return 0;
        const auto count = min(size, item.bytes.size - offset);
        memcpy(out, item.bytes.data + offset, count);
        return count;
    }

    Result<Written> write_lease(FileKey key, usize offset, Bytes bytes, Write mode) {
        if (!(key.value & writable))
            return std::unexpected(Status::denied);
        auto *item = tree_.find(key.id());
        if (!item || item->directory())
            return std::unexpected(Status::missing);
        return tree_.write(*item, offset, bytes, mode);
    }

  public:
    // A request borrows its immutable admission snapshot. A lease already
    // conveys its access rights and never performs another path check.
    FileSystem(Tree &tree, const boot::Archive &archive, const identity::Credentials &caller)
        : tree_(tree), archive_(archive), caller_(caller) {}

    Result<OpenInfo> open(const char *path, u64 options, auto bind) {
        if (!valid_open(options))
            return std::unexpected(Status::invalid);
        const auto flags = fs::flags(options);
        const auto at = resolve(path);
        if (!at)
            return std::unexpected(at.error());
        const auto access = flags & access_mask;
        if (!at->exists()) {
            if (!(flags & Open::create))
                return std::unexpected(Status::missing);
            if (const auto rc = may_add(*at, Type::file); rc != Status::ok)
                return std::unexpected(rc);
            const auto owner = inherit(*at->parent, Type::file, mode(options, 0644));
            OpenInfo info{0, 0, owner.mode};
            auto reserve = [&](u64 id) {
                info.object = id;
                return bind(FileKey::ram(id, access));
            };
            if (const auto rc = tree_.create(*at->parent, at->name, Type::file, owner, {}, reserve);
                rc != Status::ok)
                return std::unexpected(rc);
            return info;
        }
        if (flags & exclusive)
            return std::unexpected(Status::conflict);
        if (at->archived()) {
            if (flags & writable)
                return std::unexpected(Status::read_only);
            const auto item = boot_attributes(at->index);
            if (!item)
                return std::unexpected(item.error());
            if (const auto rc = bind(FileKey::boot(at->index)); rc != Status::ok)
                return std::unexpected(rc);
            return OpenInfo{item->inode, item->size, 0444};
        }
        auto &item = *at->item;
        if (item.directory())
            return std::unexpected(Status::is_directory);
        const auto requested =
            (access & readable ? read_data : 0) | (access & writable ? modify : 0);
        if (!allows(item, requested))
            return std::unexpected(Status::denied);
        if (const auto rc = bind(FileKey::ram(item.id(), access)); rc != Status::ok)
            return std::unexpected(rc);
        if (flags & Open::truncate) {
            if (auto result = tree_.write(item, 0, {}, Write::replace); !result)
                return std::unexpected(result.error());
        }
        return OpenInfo{item.id(), item.record.length, u16(item.record.owner.mode & 0777)};
    }

    Result<Metadata> attributes(const char *path) const {
        const auto at = resolve(path);
        if (!at)
            return std::unexpected(at.error());
        if (!at->exists())
            return std::unexpected(Status::missing);
        return at->archived() ? boot_attributes(at->index) : attributes(*at->item);
    }

    Result<Metadata> attributes(FileKey key) const {
        if (key.archived()) {
            if (key.id() && key.id() <= archive_.count())
                return boot_attributes(key.id() - 1);
        } else if (const auto *item = tree_.find(key.id()); item && !item->directory()) {
            return attributes(*item);
        }
        return std::unexpected(Status::missing);
    }

    Status chmod(const char *path, u64 mode) {
        const auto at = editable(path);
        if (!at)
            return at.error();
        if (!at->item)
            return Status::missing;
        const auto &owner = at->item->record.owner;
        if (const auto rc = change_mode(caller_, owner.uid, owner.gid, at->item->directory(), mode);
            rc != Status::ok)
            return rc;
        tree_.chmod(*at->item, mode);
        return Status::ok;
    }

    Result<usize> extent(FileKey key) const {
        if (key.archived()) {
            if (key.id() && key.id() <= archive_.count())
                return boot_view(key.id() - 1).transform([](View item) { return item.length; });
        } else if (const auto *item = tree_.find(key.id()); item && !item->directory()) {
            return item->record.length;
        }
        return std::unexpected(Status::missing);
    }

    Result<usize> read_at(FileKey key, usize offset, u8 *out, usize count) const {
        if (!key.can_read())
            return std::unexpected(Status::denied);
        if (key.archived()) {
            if (key.id() && key.id() <= archive_.count())
                return read_boot(key.id() - 1, offset, out, count);
        } else if (auto *item = tree_.find(key.id()); item && !item->directory()) {
            return tree_.read(*item, offset, out, count);
        }
        return std::unexpected(Status::missing);
    }

    Result<Written> write_at(FileKey key, usize offset, Bytes bytes, bool append) {
        return write_lease(key, offset, bytes, append ? Write::append : Write::positional);
    }

    Status clear(FileKey key) {
        const auto result = write_lease(key, 0, {}, Write::replace);
        return result ? Status::ok : result.error();
    }

    Result<usize> read(const char *path, usize offset, u8 *out, usize count) const {
        const auto at = resolve(path);
        if (!at)
            return std::unexpected(at.error());
        if (!at->exists())
            return std::unexpected(Status::missing);
        if (at->archived())
            return read_boot(at->index, offset, out, count);
        if (at->item->directory())
            return std::unexpected(Status::is_directory);
        if (!allows(*at->item, read_data))
            return std::unexpected(Status::denied);
        return tree_.read(*at->item, offset, out, count);
    }

    Status enter(const char *path, Canonical &directory) const {
        const auto at = resolve(path, &directory);
        if (!at)
            return at.error();
        if (!at->exists())
            return Status::missing;
        if (at->archived() || !at->item->directory())
            return Status::not_directory;
        return allows(*at->item, search) ? Status::ok : Status::denied;
    }

    Result<View> inspect(const char *path) const {
        const auto at = resolve(path);
        if (!at)
            return std::unexpected(at.error());
        if (!at->exists())
            return std::unexpected(Status::missing);
        if (at->archived())
            return boot_view(at->index);
        return view(*at->item);
    }

    Status list(const char *path, u64 cursor, auto append) const {
        const auto at = resolve(path);
        if (!at)
            return at.error();
        if (!at->exists())
            return Status::missing;
        if (at->archived() || !at->item->directory())
            return Status::not_directory;
        if (!allows(*at->item, read_data | search))
            return Status::denied;
        if (at->item->id() == boot_directory) {
            while (cursor < archive_.count()) {
                const auto item = boot_view(cursor);
                if (!item)
                    return item.error();
                if (!append(*item, ++cursor))
                    break;
            }
        } else {
            while (auto *item = tree_.next(*at->item, cursor))
                if (!append(view(*item), ++cursor))
                    break;
        }
        return Status::ok;
    }

    Status remove(const char *path, std::optional<Type> type = {}) {
        const auto at = resolve(path);
        if (!at)
            return at.error();
        // unlink never removes a directory, including a mount point.
        if (type == Type::file && at->item && at->item->directory())
            return Status::is_directory;
        if (at->protected_entry())
            return Status::read_only;
        if (!at->item)
            return Status::missing;
        if (!may_change(*at))
            return Status::denied;
        return tree_.erase(*at->parent, *at->item, type.value_or(at->item->record.type));
    }

    Status rename(const char *from, const char *to) {
        const auto source = editable(from);
        if (!source)
            return source.error();
        if (!source->item)
            return Status::missing;
        const auto target = editable(to);
        if (!target)
            return target.error();
        if (target->trailing && !source->item->directory())
            return Status::not_directory;
        if (!may_change(*source) || !may_change(*target) ||
            (source->item->directory() && source->parent != target->parent &&
             !allows(*source->item, modify)))
            return Status::denied;
        return tree_.rename(*source->parent, *source->item, *target->parent, target->name,
                            target->item);
    }

    Status create(const char *path, Type type, u64 options = 0) {
        if (!valid_mode(options) || (type != Type::file && type != Type::directory))
            return Status::invalid;
        const auto at = editable(path);
        if (!at)
            return at.error();
        if (!at->item) {
            if (const auto rc = may_add(*at, type); rc != Status::ok)
                return rc;
            const auto bits = mode(options, type == Type::directory ? 0755 : 0644);
            return tree_.create(*at->parent, at->name, type, inherit(*at->parent, type, bits), {});
        }
        if (type == Type::directory)
            return Status::conflict;
        if (at->item->directory())
            return Status::is_directory;
        return allows(*at->item, modify) ? Status::ok : Status::denied;
    }

    Status write(const char *path, Bytes data, Write action, u64 options = 0) {
        if (!valid_mode(options))
            return Status::invalid;
        const auto at = editable(path);
        if (!at)
            return at.error();
        if (!at->item) {
            if (const auto rc = may_add(*at, Type::file); rc != Status::ok)
                return rc;
            const auto owner = inherit(*at->parent, Type::file, mode(options, 0644));
            return tree_.create(*at->parent, at->name, Type::file, owner, data);
        }
        if (!allows(*at->item, modify))
            return Status::denied;
        const auto result = tree_.write(*at->item, 0, data, action);
        return result ? Status::ok : result.error();
    }
};
} // namespace services::fs
