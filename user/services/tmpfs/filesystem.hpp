#pragma once
#include "store.hpp"
#include <xc/boot/archive.hpp>

namespace services::fs {
static_assert(sizeof(boot::Entry::name) == name_size);

class FileSystem {
    Tree &tree_;
    const boot::Archive &archive_;

    // An index is relative to the selected namespace. The archive
    // supplies the children of /boot. All other locations belong to RAM.
    struct Location {
        unsigned parent, index;
        Name name;

        bool archived() const { return parent == boot_directory; }

        bool protected_entry() const {
            return archived() || index == root || index == boot_directory;
        }
    };

    unsigned child(unsigned parent, Name name) const {
        if (parent != boot_directory)
            return tree_.child(parent, name);
        const auto index = archive_.find(name.data, name.size);
        return index < 0 ? missing : unsigned(index);
    }

    bool directory(const Location &at) const {
        return !at.archived() && tree_.record(at.index).type == Type::directory;
    }

    Result<Location> resolve(const char *path) const {
        if (path[0] != '/')
            return std::unexpected(Status::invalid);
        if (!path[1])
            return Location{root, root, {}};
        unsigned parent = root;
        for (auto *start = path + 1;;) {
            const auto name = Name::component(start);
            if (!name)
                return std::unexpected(name.error());
            const Location at{parent, child(parent, *name), *name};
            start += name->size;
            if (!*start)
                return at;
            if (at.index == missing)
                return std::unexpected(Status::missing);
            if (!directory(at))
                return std::unexpected(Status::not_directory);
            parent = at.index;
            ++start;
        }
    }

    Result<Location> editable(const char *path) const {
        auto at = resolve(path);
        if (at && at->protected_entry())
            return std::unexpected(Status::read_only);
        return at;
    }

    Result<View> view(unsigned parent, unsigned id) const {
        if (parent != boot_directory)
            return tree_.view(id);
        const auto entry = archive_.entry(id);
        if (!entry.name)
            return std::unexpected(Status::bad_image);
        return View{{entry.name, entry.length}, Type::file, entry.bytes};
    }

  public:
    FileSystem(Tree &tree, const boot::Archive &archive) : tree_(tree), archive_(archive) {}

    Result<View> inspect(const char *path) const {
        const auto at = resolve(path);
        if (!at)
            return std::unexpected(at.error());
        if (at->index == missing)
            return std::unexpected(Status::missing);
        return view(at->parent, at->index);
    }

    Result<View> list(const char *path, u64 cursor) const {
        const auto at = resolve(path);
        if (!at)
            return std::unexpected(at.error());
        if (at->index == missing)
            return std::unexpected(Status::missing);
        if (!directory(*at))
            return std::unexpected(Status::not_directory);
        unsigned id;
        if (at->index == boot_directory) {
            if (cursor >= archive_.count())
                return View{};
            id = cursor;
        } else {
            id = tree_.next(at->index, cursor);
            if (id == missing)
                return View{};
        }
        auto item = view(at->index, id);
        if (item)
            item->next = u64(id) + 1;
        return item;
    }

    Status remove(const char *path, Type type) {
        const auto at = editable(path);
        if (!at)
            return at.error();
        if (at->index == missing)
            return Status::missing;
        if (tree_.record(at->index).type != type)
            return type == Type::directory ? Status::not_directory : Status::is_directory;
        return tree_.erase(at->index);
    }

    Status create(const char *path, Type type) {
        if (type == Type::empty)
            return Status::invalid;
        const auto at = editable(path);
        if (!at)
            return at.error();
        if (at->index == missing)
            return tree_.create(at->parent, at->name, type, {});
        if (type == Type::directory)
            return Status::conflict;
        return directory(*at) ? Status::is_directory : Status::ok;
    }

    Status write(const char *path, Bytes data, Write mode) {
        const auto at = editable(path);
        if (!at)
            return at.error();
        if (at->index == missing)
            return tree_.create(at->parent, at->name, Type::file, data);
        if (directory(*at))
            return Status::is_directory;
        return tree_.write(at->index, data, mode);
    }
};
} // namespace services::fs
