#pragma once
#include "store.hpp"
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

    struct Location {
        Inode *parent, *item;
        Name name;
        i64 index{-1};

        bool archived() const { return parent->id() == boot_directory; }

        bool exists() const { return archived() ? index >= 0 : item != nullptr; }

        bool protected_entry() const {
            return archived() || (item && item->id() <= boot_directory);
        }
    };

    Result<Location> resolve(const char *path) const {
        if (path[0] != '/')
            return std::unexpected(Status::invalid);
        auto *parent = &tree_.top();
        if (!path[1])
            return Location{parent, parent, {}};
        for (auto *start = path + 1;;) {
            const auto name = Name::component(start);
            if (!name)
                return std::unexpected(name.error());
            Location at{parent, nullptr, *name};
            if (at.archived())
                at.index = archive_.find(name->data, name->size);
            else
                at.item = tree_.child(*parent, *name);
            start += name->size;
            if (!*start)
                return at;
            if (!at.exists())
                return std::unexpected(Status::missing);
            if (at.archived() || !at.item->directory())
                return std::unexpected(Status::not_directory);
            parent = at.item;
            ++start;
        }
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

  public:
    FileSystem(Tree &tree, const boot::Archive &archive) : tree_(tree), archive_(archive) {}

    Status open(const char *path, u64 flags, auto bind) {
        if (!valid_open(flags))
            return Status::invalid;
        const auto at = resolve(path);
        if (!at)
            return at.error();
        const auto access = flags & access_mask;
        if (!at->exists()) {
            if (!(flags & Open::create))
                return Status::missing;
            if (at->archived())
                return Status::read_only;
            return tree_.create(*at->parent, at->name, Type::file, {},
                                [&](u64 id) { return bind(FileKey::ram(id, access)); });
        }
        if (flags & exclusive)
            return Status::conflict;
        if (at->archived())
            return flags & writable ? Status::read_only : bind(FileKey::boot(at->index));
        if (at->item->directory())
            return Status::is_directory;
        const auto rc = bind(FileKey::ram(at->item->id(), access));
        if (rc != Status::ok || !(flags & Open::truncate))
            return rc;
        auto result = tree_.write(*at->item, 0, {}, Write::replace);
        return result ? Status::ok : result.error();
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
        if (!(key.value & writable))
            return std::unexpected(Status::denied);
        auto *item = tree_.find(key.id());
        if (!item || item->directory())
            return std::unexpected(Status::missing);
        return tree_.write(*item, offset, bytes, append ? Write::append : Write::positional);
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
        return tree_.read(*at->item, offset, out, count);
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
        const auto at = editable(path);
        if (!at)
            return at.error();
        if (!at->item)
            return Status::missing;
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
        return tree_.rename(*source->parent, *source->item, *target->parent, target->name,
                            target->item);
    }

    Status create(const char *path, Type type) {
        if (type != Type::file && type != Type::directory)
            return Status::invalid;
        const auto at = editable(path);
        if (!at)
            return at.error();
        if (!at->item)
            return tree_.create(*at->parent, at->name, type, {});
        if (type == Type::directory)
            return Status::conflict;
        return at->item->directory() ? Status::is_directory : Status::ok;
    }

    Status write(const char *path, Bytes data, Write mode) {
        const auto at = editable(path);
        if (!at)
            return at.error();
        if (!at->item)
            return tree_.create(*at->parent, at->name, Type::file, data);
        const auto result = tree_.write(*at->item, 0, data, mode);
        return result ? Status::ok : result.error();
    }
};
} // namespace services::fs
