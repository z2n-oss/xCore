#pragma once
#include "discovery.hpp"
#include "protocol/files.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/text.hpp>

namespace services::fs {
struct Listing {
    Entry rows[entries_per_reply];
    usize count{};
    u64 next{};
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

inline Result<Entry> decode_entry(const Message &reply) {
    if (!reply.length || reply.length >= name_size || reply.text[reply.length] || reply.args[0] > 1)
        return std::unexpected(Status::invalid);
    Entry entry{.size = reply.args[1], .directory = u8(reply.args[0])};
    memcpy(entry.name, reply.text, reply.length);
    return entry;
}

inline Result<Listing> decode_listing(const Message &reply, u64 cursor) {
    const auto next = reply.args[0];
    if (reply.length > abi::max_text || reply.length % sizeof(Entry) ||
        (next && (next <= cursor || !reply.length)))
        return std::unexpected(Status::invalid);
    Listing result;
    result.count = reply.length / sizeof(Entry);
    result.next = next;
    memcpy(result.rows, reply.text, reply.length);
    for (usize i = 0; i < result.count; ++i) {
        const auto &entry = result.rows[i];
        if (!entry.name[0] || entry.name[name_size - 1] || entry.directory > 1)
            return std::unexpected(Status::invalid);
    }
    return result;
}

inline Result<Entry> stat(const char *path) {
    return query(FileOp::stat, path, 0).and_then(decode_entry);
}

inline Result<Listing> list(const char *path, u64 cursor) {
    return query(FileOp::list, path, cursor).and_then([cursor](const Message &m) {
        return decode_listing(m, cursor);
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
