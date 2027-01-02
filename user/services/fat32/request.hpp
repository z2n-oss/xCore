#pragma once
#include "filesystem.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>

namespace services::fat32 {
constexpr bool packed_paths(const Message &call) {
    const auto first = call.args[2], second = call.args[3];
    return first && first <= fs::max_path && second <= fs::max_path &&
           (bool(second) == (FileOp(call.op) == FileOp::rename));
}

[[nodiscard]] inline Result<Message> handle(FileSystem &files, const Event &event,
                                            Buffer shared = {}) {
    const auto &call = event.message;
    const auto op = FileOp(call.op);
    const bool writing = op == FileOp::write || op == FileOp::append;
    if (!writing && call.length)
        return std::unexpected(Status::invalid);
    const auto edited = [](Status rc) -> Result<Message> {
        if (rc != Status::ok)
            return std::unexpected(rc);
        return {};
    };
    if (op == FileOp::sync) {
        if (shared.data)
            return std::unexpected(Status::invalid);
        return edited(files.sync());
    }

    char copy[2 * fs::max_path];
    const char *path = call.text, *other = path + fs::path_size, *bytes = other;
    if (shared.data) {
        const auto first = call.args[2], second = call.args[3];
        if (!packed_paths(call) || shared.size < first + second || call.length > abi::max_text)
            return std::unexpected(Status::invalid);
        // Snapshot each borrowed name before validation. No client write
        // can redirect a request between lookup and disk publication.
        memcpy(copy, shared.data, first + second);
        path = copy;
        other = copy + first;
        bytes = call.text;
        if (xc::detail::bounded_length(path, first) != first - 1 ||
            (second && xc::detail::bounded_length(other, second) != second - 1))
            return std::unexpected(Status::invalid);
    } else if (call.args[2] || call.args[3] || path[fs::path_size - 1] ||
               (op == FileOp::rename && other[fs::path_size - 1]) || call.length > fs::payload) {
        return std::unexpected(Status::invalid);
    }
    if (!FileSystem::visible(path) || (op == FileOp::rename && !FileSystem::visible(other)))
        return std::unexpected(Status::denied);

    Message out{};
    switch (op) {
    case FileOp::stat: {
        auto entry = files.inspect(path);
        if (!entry)
            return std::unexpected(entry.error());
        out.args[0] = entry->directory;
        out.args[1] = entry->size;
        return out;
    }
    case FileOp::list: {
        auto cursor = call.args[0];
        auto entry = files.next(path, cursor);
        if (!entry)
            return std::unexpected(entry.error());
        if (!cursor)
            return out;
        const auto n = length(entry->name);
        out.args[0] = cursor;
        out.args[1] = entry->size;
        out.args[2] = entry->directory;
        out.args[3] = n;
        if (n <= sizeof(out.text)) {
            memcpy(out.text, entry->name, n);
            out.length = n;
        } else if (shared.data && shared.size >= n) {
            memcpy(shared.data, entry->name, n);
        } else {
            return std::unexpected(Status::too_large);
        }
        return out;
    }
    case FileOp::create:
    case FileOp::mkdir:
        return edited(files.create(path, op == FileOp::mkdir));
    case FileOp::read: {
        auto n = files.read(path, call.args[0], out.text, sizeof(out.text));
        if (!n)
            return std::unexpected(n.error());
        out.length = *n;
        return out;
    }
    case FileOp::write:
    case FileOp::append:
        return edited(files.write(path, {reinterpret_cast<const u8 *>(bytes), call.length},
                                  op == FileOp::append ? Mode::append : Mode::replace));
    case FileOp::rename:
        return edited(files.rename(path, other));
    case FileOp::remove:
    case FileOp::rmdir:
        return edited(files.remove(path, op == FileOp::rmdir ? Kind::directory : Kind::file));
    case FileOp::remove_any:
        return edited(files.remove(path, Kind::any));
    case FileOp::open:
        return edited(files.open(path, call.args[1], event.token(), Handle{call.args[0]}));
    default:
        return std::unexpected(Status::unsupported);
    }
}
} // namespace services::fat32
