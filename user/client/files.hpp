#pragma once
#include "files_path.hpp"

namespace services::fs {
struct Metadata {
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

inline Result<Metadata> metadata(const Message &reply) {
    if (reply.length)
        return decode_entry(reply).transform(
            [](const Entry &e) { return Metadata{e.size, bool(e.directory)}; });
    if (reply.args[0] > 1)
        return std::unexpected(Status::invalid);
    return Metadata{reply.args[1], bool(reply.args[0])};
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
    if (reply.call.length) {
        if (length != reply.call.length || length > abi::max_text)
            return std::unexpected(Status::invalid);
        memcpy(row.name, reply.call.text, length);
    } else {
        if (!reply.mapping || length > reply.mapping.size())
            return std::unexpected(Status::invalid);
        memcpy(row.name, reply.mapping.data<char>(), length);
    }
    if (xc::length(row.name) != length)
        return std::unexpected(Status::invalid);
    row.size = size;
    row.directory = directory;
    result.count = 1;
    result.next = next;
    return result;
}

inline Result<Metadata> stat(const char *path) {
    auto target = resolve(path);
    if (!target)
        return std::unexpected(target.error());
    return query(FileOp::stat, *target, 0).and_then(metadata);
}

inline Result<Listing> list(const char *path, u64 cursor) {
    auto target = resolve(path);
    if (!target)
        return std::unexpected(target.error());
    if (target->mount == Slot::data) {
        // Retry only a read-only listing whose result exceeded the text array.
        PathCall request;
        if (const auto rc = request.encode(FileOp::list, *target, cursor); rc != Status::ok)
            return std::unexpected(rc);
        auto status = request.send(*target);
        if (status == Status::too_large && !request.handle) {
            status = request.encode(FileOp::list, *target, cursor, "", nullptr, true);
            if (status == Status::ok)
                status = request.send(*target);
        }
        if (status != Status::ok)
            return std::unexpected(status);
        return decode_name(request, cursor);
    }
    const bool root = equal(target->path, "/") && service(Slot::data);
    if (root && !cursor) {
        Listing result;
        result.rows[0] = {0, true, "data"};
        result.count = result.next = 1;
        return result;
    }
    const auto index = cursor - root;
    auto result = query(FileOp::list, *target, index).and_then([index](const Message &response) {
        return decode_listing(response, index);
    });
    if (result && root && result->next) {
        if (result->next == UINT64_MAX)
            return std::unexpected(Status::invalid);
        ++result->next;
    }
    return result;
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

inline Status open(const Target &target, Handle lease, u64 flags) {
    PathCall request;
    if (const auto rc = request.encode(FileOp::open, target, lease.value); rc != Status::ok)
        return rc;
    request.call.args[1] = flags;
    return request.send(target);
}

inline Status rename(const Target &from, const Target &to) {
    PathCall request;
    if (const auto rc = request.encode(FileOp::rename, from, 0, "", &to); rc != Status::ok)
        return rc;
    return request.send(from);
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

inline Status sync(const char *path = "/data") {
    auto target = resolve(path);
    return target ? sync(*target) : target.error();
}
} // namespace services::fs
