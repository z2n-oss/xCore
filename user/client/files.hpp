#pragma once
#include "files_path.hpp"

namespace services::fs {
struct Info {
    u64 size;
    bool directory;
};

struct Row {
    u64 size;
    bool directory;
    char name[long_name_size];
};

struct Listing {
    Row rows[entries_per_reply]{};
    usize count{};
    u64 next{};
};

// Inline encoding is also used by native clients that post their own SQEs.
inline Result<Message> encode(FileOp op, const char *path, u64 position, const char *data = "") {
    if (!path || *path != '/')
        return std::unexpected(Status::invalid);
    PathCall request;
    const auto rc = request.encode(op, {{}, path, Slot::filesystem}, position, data);
    if (rc != Status::ok)
        return std::unexpected(rc);
    return request.call;
}

inline Result<Message> query(FileOp op, const Target &target, u64 position, const char *data = "") {
    PathCall request;
    if (const auto rc = request.encode(op, target, position, data); rc != Status::ok)
        return std::unexpected(rc);
    if (const auto rc = request.send(target); rc != Status::ok)
        return std::unexpected(rc);
    return request.call;
}

inline Result<Entry> decode_entry(const Message &reply) {
    if (!reply.length || reply.length >= name_size || reply.text[reply.length] || reply.args[0] > 1)
        return std::unexpected(Status::invalid);
    Entry entry{.size = reply.args[1], .directory = u8(reply.args[0])};
    memcpy(entry.name, reply.text, reply.length);
    return entry;
}

inline Result<Info> metadata(const Message &reply) {
    if (reply.length)
        return decode_entry(reply).transform(
            [](const Entry &e) { return Info{e.size, bool(e.directory)}; });
    if (reply.args[0] > 1)
        return std::unexpected(Status::invalid);
    return Info{reply.args[1], bool(reply.args[0])};
}

inline Result<Listing> decode_listing(const Message &reply, u64 cursor) {
    const auto next = reply.args[0];
    if (reply.length > abi::max_text || reply.length % sizeof(Entry) ||
        (next && (next <= cursor || !reply.length)))
        return std::unexpected(Status::invalid);
    Listing result;
    result.count = reply.length / sizeof(Entry);
    result.next = next;
    for (usize i = 0; i < result.count; ++i) {
        Entry entry;
        memcpy(&entry, reply.text + i * sizeof(Entry), sizeof(entry));
        if (!entry.name[0] || entry.name[name_size - 1] || entry.directory > 1)
            return std::unexpected(Status::invalid);
        auto &row = result.rows[i];
        memcpy(row.name, entry.name, name_size);
        row.directory = entry.directory;
        row.size = entry.size;
    }
    return result;
}

inline Result<Listing> decode_name(const PathCall &reply, u64 cursor) {
    const auto &[next, size, directory, length] = reply.call.args;
    if (!length && !next && !reply.call.length)
        return Listing{};
    if (!length || length >= long_name_size || next <= cursor || directory > 1)
        return std::unexpected(Status::invalid);
    Listing result;
    auto &row = result.rows[0];
    const auto text = reply.text(length);
    if (!text)
        return std::unexpected(text.error());
    memcpy(row.name, *text, length);
    row.size = size;
    row.directory = directory;
    result.count = 1;
    result.next = next;
    return result;
}

inline Result<Info> stat(const char *path) {
    auto target = resolve(path);
    if (!target)
        return std::unexpected(target.error());
    return query(FileOp::stat, *target, 0).and_then(metadata);
}

inline Status enter(const char *path, char (&directory)[max_path]) {
    const auto target = route(path, service(Slot::filesystem), service(Slot::root), directory);
    if (!target)
        return target.error();
    PathCall reply;
    if (const auto rc = reply.fetch(FileOp::enter, *target); rc != Status::ok)
        return rc;
    const auto count = reply.call.args[3];
    const auto text = reply.text(count);
    if (!text || count >= max_path || **text != '/')
        return Status::invalid;
    memcpy(directory, *text, count);
    directory[count] = 0;
    return Status::ok;
}

inline Result<Metadata> decode_attributes(const Message &reply) {
    Metadata out;
    if (reply.length != sizeof(out))
        return std::unexpected(Status::invalid);
    memcpy(&out, reply.text, sizeof(out));
    if (!out.inode || (out.mode & ~0177777u) ||
        reply.args[0] != ((out.mode & 0170000) == 0040000) || reply.args[1] != out.size)
        return std::unexpected(Status::invalid);
    return out;
}

inline Result<Metadata> attributes(const Target &target, bool follow = true) {
    return query(follow ? FileOp::attributes : FileOp::lstat, target, 0)
        .and_then(decode_attributes);
}

inline Result<Metadata> attributes(Handle port, Handle lease) {
    auto call = message(FileOp::fstat);
    call.args[0] = lease.value;
    const auto result = request(port, call);
    if (result.status != Status::ok)
        return std::unexpected(result.status);
    return decode_attributes(result.message);
}

inline Status mkdir(const Target &target, u16 permissions) {
    const auto result = query(FileOp::mkdir, target, with_mode(0, permissions));
    return result ? Status::ok : result.error();
}

inline Status chmod(const Target &target, u16 permissions) {
    const auto result = query(FileOp::chmod, target, permissions);
    return result ? Status::ok : result.error();
}

inline Result<Listing> list(const char *path, u64 cursor) {
    auto target = resolve(path);
    if (!target)
        return std::unexpected(target.error());
    if (target->mount == Slot::root) {
        PathCall request;
        if (const auto rc = request.fetch(FileOp::list, *target, cursor); rc != Status::ok)
            return std::unexpected(rc);
        return decode_name(request, cursor);
    }
    return query(FileOp::list, *target, cursor).and_then([cursor](const Message &response) {
        return decode_listing(response, cursor);
    });
}

inline Result<Message> read(const char *path, u64 offset) {
    auto target = resolve(path);
    if (!target)
        return std::unexpected(target.error());
    return query(FileOp::read, *target, offset);
}

inline Status edit(FileOp op, const char *path, const char *data) {
    auto target = resolve(path);
    if (!target)
        return target.error();
    const auto result = query(op, *target, 0, data);
    return result ? Status::ok : result.error();
}

inline Result<OpenInfo> open(const Target &target, Handle lease, u64 flags) {
    PathCall request;
    if (const auto rc = request.encode(FileOp::open, target, lease.value); rc != Status::ok)
        return std::unexpected(rc);
    request.call.args[1] = flags;
    if (const auto rc = request.send(target); rc != Status::ok)
        return std::unexpected(rc);
    const auto &fields = request.call.args;
    if (request.call.length || !fields[0] || fields[1] > INT64_MAX || fields[2] > 0777 || fields[3])
        return std::unexpected(Status::invalid);
    return OpenInfo{fields[0], fields[1], u16(fields[2])};
}

struct OpenFile {
    UniqueHandle lease;
    OpenInfo info;
};

inline Result<OpenFile> open(const Target &target, u64 flags) {
    auto lease = create_lease(target.port);
    if (!lease)
        return std::unexpected(lease.error());
    const auto info = open(target, lease->get(), flags);
    if (!info)
        return std::unexpected(info.error());
    return OpenFile{std::move(*lease), *info};
}

inline Status pair(FileOp op, const Target &from, const Target &to) {
    PathCall request;
    if (const auto rc = request.encode(op, from, 0, "", &to); rc != Status::ok)
        return rc;
    return request.send(from);
}

inline Status symlink(const char *raw_target, const Target &link) {
    const auto result = query(FileOp::symlink, link, 0, raw_target);
    return result ? Status::ok : result.error();
}

inline Result<usize> readlink(const Target &link, char *out, usize capacity) {
    if (!capacity)
        return std::unexpected(Status::invalid);
    if (!out)
        return std::unexpected(Status::fault);
    PathCall request;
    if (const auto rc = request.fetch(FileOp::readlink, link); rc != Status::ok)
        return std::unexpected(rc);
    const auto length = request.call.args[0];
    if (length >= max_path)
        return std::unexpected(Status::invalid);
    const auto text = request.text(length);
    if (!text)
        return std::unexpected(text.error());
    const auto count = min(length, capacity);
    memcpy(out, *text, count);
    return count;
}

inline Status link(const Target &from, const Target &to) {
    return pair(FileOp::link, from, to);
}

inline Status rename(const Target &from, const Target &to) {
    return pair(FileOp::rename, from, to);
}

inline Status rename(const char *from, const char *to) {
    auto a = resolve(from);
    if (!a)
        return a.error();
    auto b = resolve(to);
    return b ? rename(*a, *b) : b.error();
}

inline Status remove(const Target &target, bool allow_directory) {
    const auto result = query(allow_directory ? FileOp::remove_any : FileOp::remove, target, 0);
    return result ? Status::ok : result.error();
}

inline Status sync(Handle port) {
    return request(port, message(FileOp::sync)).status;
}

inline Status sync(const Target &target) {
    return sync(target.port);
}

inline Status sync(const char *path = "/") {
    auto target = resolve(path);
    return target ? sync(*target) : target.error();
}
} // namespace services::fs
