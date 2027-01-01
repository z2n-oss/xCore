#pragma once
#include "discovery.hpp"
#include "protocol/files.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/text.hpp>

namespace services::fs {
struct Entry {
    char name[32];
    bool directory;
    u64 size;
    u64 next;
};

inline Result<Message> encode(FileOp op, const char *path, u64 position, const char *data = "") {
    if (*path != '/')
        return std::unexpected(Status::invalid);
    auto call = message(op);
    if (!copy_string(call.text, path_size, path))
        return std::unexpected(Status::too_large);
    call.args[0] = position;
    const auto size = length(data);
    if (size) {
        if (op != FileOp::write && op != FileOp::append)
            return std::unexpected(Status::invalid);
        if (size > payload)
            return std::unexpected(Status::too_large);
        call.length = size;
        memcpy(call.text + path_size, data, size);
    }
    return call;
}

inline Result<Message> query(FileOp op, const char *path, u64 position, const char *data = "") {
    auto call = encode(op, path, position, data);
    if (!call)
        return std::unexpected(call.error());
    const auto response = request(service(Slot::filesystem), *call);
    if (response.status != Status::ok)
        return std::unexpected(response.status);
    return response.message;
}

inline Result<Entry> decode_entry(const Message &reply, u64 cursor, bool listing) {
    if (!reply.length && listing)
        return Entry{};
    if (!reply.length || reply.length >= sizeof(Entry::name) || reply.text[reply.length] ||
        reply.args[0] > 1 || (listing && reply.args[2] <= cursor))
        return std::unexpected(Status::invalid);
    Entry entry{};
    memcpy(entry.name, reply.text, reply.length);
    entry.directory = reply.args[0];
    entry.size = reply.args[1];
    entry.next = reply.args[2];
    return entry;
}

inline Result<Entry> stat(const char *path) {
    return query(FileOp::stat, path, 0).and_then([](const Message &reply) {
        return decode_entry(reply, 0, false);
    });
}

inline Result<Entry> list(const char *path, u64 cursor) {
    return query(FileOp::list, path, cursor).and_then([cursor](const Message &reply) {
        return decode_entry(reply, cursor, true);
    });
}

inline Result<Message> read(const char *path, u64 offset) {
    return query(FileOp::read, path, offset);
}

inline Status edit(FileOp op, const char *path, const char *data) {
    const auto result = query(op, path, 0, data);
    return result ? Status::ok : result.error();
}
} // namespace services::fs
