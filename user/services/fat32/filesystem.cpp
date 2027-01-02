#include "filesystem.hpp"
#include "names.hpp"
#include <xc/ownership.hpp>

namespace services::fat32 {
namespace {
// An exact uppercase 8.3 name has no second short alias.
constexpr char private_root[] = "/XC$OPEN";

// No old grant can observe a reused slot. Until the disk publishes the
// result, a replacement service treats this object's binding as unknown.
class Edit {
    Catalog &catalog_;
    Volume &volume_;
    OpenRecord *file_;
    OpenRecord::State prior_{};

  public:
    Edit(Catalog &catalog, Volume &volume, OpenRecord *file)
        : catalog_(catalog), volume_(volume), file_(file) {
        if (file_) {
            prior_ = OpenRecord::State(file_->state);
            catalog_.suspend(*file_);
        }
    }

    Edit(const Edit &) = delete;
    Edit &operator=(const Edit &) = delete;

    void commit(Reference where, bool detach = false) {
        if (file_) {
            catalog_.publish(*file_, where, detach ? OpenRecord::detached : prior_);
            file_ = nullptr;
        }
    }

    ~Edit() {
        // The engine latches every error after publication starts.
        if (file_ && volume_.status() == Status::ok)
            commit(file_->where);
    }
};
} // namespace

bool FileSystem::visible(const char *path) {
    if (!path || *path != '/')
        return false;
    auto *end = path + 1;
    while (*end && *end != '/')
        ++end;
    return !media::Component{path + 1, usize(end - path - 1)}.matches(private_root + 1);
}

Result<Entry> FileSystem::next(const char *path, u64 &cursor) {
    for (;;) {
        auto entry = volume_.next(path, cursor);
        if (!entry || !cursor || path[1] ||
            !media::Component{entry->name, length(entry->name)}.matches(private_root + 1))
            return entry;
    }
}

Result<OpenRecord *> FileSystem::opened(const Entry &file) {
    if (file.directory)
        return nullptr;
    return catalog_.lookup(file.reference);
}

Status FileSystem::attach() {
    const auto status = catalog_.attach(volume_.serial());
    if (status != Status::ok)
        return status;
    if (catalog_.private_cluster()) {
        const auto entry = volume_.inspect(private_root);
        if (!entry || !entry->directory || !entry->hidden ||
            entry->reference.first != catalog_.private_cluster() || entry->reference.preceding ||
            !equal(entry->name, private_root + 1))
            return Status::interrupted;
    }
    return Status::ok;
}

Status FileSystem::prepare_directory() {
    if (catalog_.private_cluster())
        return Status::ok;
    // create(directory) refuses any existing match, including an imported
    // alias. Never adopt a directory found on disk after a cold reboot.
    const auto rc = volume_.create(private_root, true, true);
    if (rc != Status::ok)
        return rc;
    const auto item = volume_.inspect(private_root);
    if (!item)
        return item.error();
    catalog_.private_cluster(item->reference.first);
    return Status::ok;
}

Status FileSystem::detach_path(TextWriter &out, const OpenRecord &file) {
    if (const auto rc = prepare_directory(); rc != Status::ok)
        return rc;
    out.append(private_root).append('/').decimal(file.id);
    if (out.truncated())
        return Status::limit;
    const auto old = volume_.inspect(out.c_str());
    if (old)
        return Status::conflict;
    return old.error() == Status::missing ? Status::ok : old.error();
}

Status FileSystem::collect() {
    // Events are hints. Query every active grant, including those inherited
    // across a service crash, and rearm the live ones before retiring files.
    for (u64 index = 0;;) {
        auto *row = catalog_.nth(index);
        if (!row)
            break;
        if (row->state == OpenRecord::grant) {
            const auto live = leases_.live(row->id);
            if (!live)
                return live.error();
            if (!*live) {
                catalog_.release(*row);
                continue;
            }
        }
        ++index;
    }
    bool retained = false;
    for (u64 index = 0;;) {
        auto *row = catalog_.nth(index);
        if (!row)
            break;
        const bool detached = row->state == OpenRecord::detached;
        if (row->state == OpenRecord::grant || row->references ||
            (detached && volume_.read_only())) {
            retained |= detached;
            ++index;
            continue;
        }
        if (detached) {
            catalog_.suspend(*row);
            if (const auto rc = volume_.remove(row->where); rc != Status::ok)
                return rc;
        }
        catalog_.release(*row);
    }
    if (!retained && catalog_.private_cluster() && !volume_.read_only()) {
        const auto cluster = catalog_.private_cluster();
        catalog_.private_cluster(0);
        const auto rc = volume_.remove(private_root, Kind::directory);
        if (rc == Status::not_empty)
            catalog_.private_cluster(cluster);
        else if (rc != Status::ok)
            return rc;
    }
    return Status::ok;
}

Result<fs::OpenInfo> FileSystem::open(const char *path, u64 flags, abi::ReplyToken token,
                                      Handle lease) {
    if (!fs::valid_open(flags))
        return std::unexpected(Status::invalid);
    const auto item = volume_.inspect(path);
    OpenRecord *file = nullptr;
    if (!item) {
        if (item.error() != Status::missing || !(flags & fs::create))
            return std::unexpected(item.error());
        if (volume_.read_only())
            return std::unexpected(Status::read_only);
    } else {
        if (flags & fs::exclusive)
            return std::unexpected(Status::conflict);
        if (item->directory)
            return std::unexpected(Status::is_directory);
        if (item->read_only && (flags & fs::writable))
            return std::unexpected(Status::read_only);
        const auto old = opened(*item);
        if (!old)
            return std::unexpected(old.error());
        file = *old;
    }

    // Reserve and bind a fresh, inactive key before any disk mutation.
    // Failure even after binding cannot authorize access through this key.
    const auto grant = catalog_.reserve();
    if (!grant)
        return std::unexpected(grant.error());
    ScopeExit undo_grant([&] { catalog_.release(**grant); });
    const bool fresh = !file;
    if (fresh) {
        const auto slot = catalog_.reserve();
        if (!slot)
            return std::unexpected(slot.error());
        file = *slot;
    }
    ScopeExit undo_object([&] {
        if (fresh)
            catalog_.release(*file);
    });
    if (const auto rc = leases_.bind(token, lease, (*grant)->id); rc != Status::ok)
        return std::unexpected(rc);
    const auto live = leases_.live((*grant)->id);
    if (!live || !*live)
        return std::unexpected(live ? Status::cancelled : live.error());

    if (!item) {
        if (const auto rc = volume_.create(path); rc != Status::ok)
            return std::unexpected(rc);
        const auto created = volume_.inspect(path);
        if (!created)
            return std::unexpected(created.error());
        file->where = created->reference;
    } else if (fresh) {
        file->where = item->reference;
    }
    if (fresh)
        catalog_.publish(*file, file->where, OpenRecord::linked);
    if (item && (flags & fs::truncate)) {
        if (const auto rc = write(*file, 0, {}, Mode::replace); rc != Status::ok)
            return std::unexpected(rc);
    }
    catalog_.activate(**grant, *file, flags & fs::access_mask);
    undo_grant.release();
    undo_object.release();
    // FAT has a read-only attribute. A newly created Unix copy can use
    // that restriction without implying a persistent Unix owner here.
    return fs::OpenInfo{file->id, file->where.bytes, u16(item && item->read_only ? 0444 : 0666)};
}

Status FileSystem::clear(u64 key) {
    const auto file = catalog_.access(key, fs::writable);
    if (!file)
        return file.error();
    return write(**file, 0, {}, Mode::replace);
}

Result<usize> FileSystem::extent(u64 key) {
    const auto file = catalog_.access(key);
    if (!file)
        return std::unexpected(file.error());
    const auto where = (*file)->where;
    if (const auto rc = volume_.validate(where); rc != Status::ok)
        return std::unexpected(rc);
    return where.bytes;
}

Result<usize> FileSystem::read_at(u64 key, u64 offset, u8 *out, usize count) {
    const auto file = catalog_.access(key, fs::readable);
    if (!file)
        return std::unexpected(file.error());
    return volume_.read((*file)->where, (*file)->point, offset, out, count);
}

Result<Written> FileSystem::write_at(u64 key, u64 offset, Bytes data, bool append) {
    const auto file = catalog_.access(key, fs::writable);
    if (!file)
        return std::unexpected(file.error());
    if (append)
        offset = (*file)->where.bytes;
    const auto rc = write(**file, offset, data, Mode::at);
    if (rc != Status::ok)
        return std::unexpected(rc);
    return Written{data.size, offset};
}

Status FileSystem::write(OpenRecord &file, u64 offset, Bytes data, Mode mode) {
    Edit change(catalog_, volume_, &file);
    auto where = file.where;
    const auto count = volume_.write(where, file.point, offset, data, mode);
    if (!count)
        return count.error();
    change.commit(where);
    return Status::ok;
}

Status FileSystem::write(const char *path, Bytes data, Mode mode) {
    const auto item = volume_.inspect(path);
    if (item) {
        if (item->directory)
            return Status::is_directory;
        const auto file = opened(*item);
        if (!file)
            return file.error();
        if (*file)
            return write(**file, 0, data, mode);
    } else if (item.error() != Status::missing)
        return item.error();
    const auto count = volume_.write(path, 0, data, mode);
    return count ? Status::ok : count.error();
}

Status FileSystem::remove(const char *path, Kind kind) {
    const auto item = volume_.inspect(path);
    if (!item)
        return item.error();
    const auto file = opened(*item);
    if (!file)
        return file.error();
    if (!*file || kind == Kind::directory)
        return volume_.remove(path, kind);
    if (item->read_only)
        return Status::read_only;
    Text<32> hidden;
    if (const auto rc = detach_path(hidden, **file); rc != Status::ok)
        return rc;
    Edit change(catalog_, volume_, *file);
    Moved result;
    const auto rc = volume_.rename(path, hidden.c_str(), nullptr, &result);
    if (rc == Status::ok)
        change.commit(result.source, true);
    return rc;
}

Status FileSystem::rename(const char *from, const char *to) {
    const auto old = volume_.inspect(from);
    if (!old)
        return old.error();
    const auto source = opened(*old);
    if (!source)
        return source.error();
    const auto target = volume_.inspect(to);
    if (!target && target.error() != Status::missing)
        return target.error();
    OpenRecord *victim = nullptr;
    Text<32> hidden;
    if (target && target->reference.position() != old->reference.position()) {
        const auto file = opened(*target);
        if (!file)
            return file.error();
        victim = *file;
        if (victim) {
            if (old->directory)
                return Status::not_directory;
            if (old->read_only || target->read_only)
                return Status::read_only;
            if (const auto rc = detach_path(hidden, *victim); rc != Status::ok)
                return rc;
        }
    }
    Edit moving(catalog_, volume_, *source);
    Edit replacing(catalog_, volume_, victim);
    Moved result;
    const auto rc = volume_.rename(from, to, victim ? hidden.c_str() : nullptr, &result);
    if (rc == Status::ok) {
        replacing.commit(result.preserved, true);
        moving.commit(result.source);
    }
    return rc;
}
} // namespace services::fat32
