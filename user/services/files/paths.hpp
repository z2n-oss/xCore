#pragma once
#include "protocol/files.hpp"
#include <xc/events.hpp>
#include <xc/objects.hpp>
#include <xc/text.hpp>

namespace services::fs {
constexpr bool paired(FileOp op) {
    return op == FileOp::rename || op == FileOp::link || op == FileOp::symlink;
}

constexpr bool packed_paths(const Message &call) {
    const auto first = call.args[2], second = call.args[3];
    return first && first <= max_path && second <= max_path &&
           bool(second) == paired(FileOp(call.op));
}

inline Result<Mapping> map_names(const Event &event) {
    if (!event.memory)
        return Mapping{};
    const auto &call = event.message;
    if (!packed_paths(call))
        return std::unexpected(Status::invalid);
    const auto op = FileOp(call.op);
    const auto access =
        op == FileOp::list || op == FileOp::readlink ? Access::read_write : Access::read;
    return Mapping::create({.length = align_up(call.args[2] + call.args[3]),
                            .memory = event.memory,
                            .access = access});
}

// A user-writable path is copied once. A rename or symlink cannot change
// targets between the permission check and the namespace edit.
struct Paths {
    char copy[2 * max_path];
    const char *first{}, *second{};
    Bytes bytes{};

    Status decode(const Message &call, Buffer shared) {
        const auto op = FileOp(call.op);
        if (call.length && op != FileOp::write && op != FileOp::append)
            return Status::invalid;
        if (shared.data) {
            const auto a = call.args[2], b = call.args[3];
            if (!packed_paths(call) || shared.size < a + b || call.length > abi::max_text)
                return Status::invalid;
            memcpy(copy, shared.data, a + b);
            first = copy;
            second = copy + a;
            if (xc::detail::bounded_length(first, a) != a - 1 ||
                (b && xc::detail::bounded_length(second, b) != b - 1))
                return Status::invalid;
            bytes = {reinterpret_cast<const u8 *>(call.text), call.length};
        } else {
            first = call.text;
            second = first + path_size;
            if (call.args[2] || call.args[3] || first[path_size - 1] ||
                (paired(op) && second[path_size - 1]) || call.length > payload)
                return Status::invalid;
            bytes = {reinterpret_cast<const u8 *>(second), call.length};
        }
        return Status::ok;
    }
};

inline Result<Message> edited(Status status) {
    if (status != Status::ok)
        return std::unexpected(status);
    return Message{};
}

inline Result<Message> listed(const char *name, u64 cursor, u64 size, bool directory,
                              Buffer shared) {
    Message out{};
    const auto n = length(name);
    out.args[0] = cursor;
    out.args[1] = size;
    out.args[2] = directory;
    out.args[3] = n;
    if (n <= sizeof(out.text)) {
        memcpy(out.text, name, n);
        out.length = n;
    } else if (shared.data && shared.size >= n) {
        memcpy(shared.data, name, n);
    } else {
        return std::unexpected(Status::too_large);
    }
    return out;
}
} // namespace services::fs
