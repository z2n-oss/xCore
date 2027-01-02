#pragma once
#include "filesystem.hpp"
#include "services/files/paths.hpp"

namespace services::fat32 {
[[nodiscard]] inline Result<Message> handle(FileSystem &files, const Event &event,
                                            Buffer shared = {}) {
    const auto &call = event.message;
    const auto op = FileOp(call.op);
    using fs::edited;
    if (op == FileOp::sync) {
        if (shared.data || call.length)
            return std::unexpected(Status::invalid);
        return edited(files.sync());
    }
    fs::Paths names;
    if (const auto rc = names.decode(call, shared); rc != Status::ok)
        return std::unexpected(rc);
    const auto *path = names.first, *other = names.second;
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
        return fs::listed(entry->name, cursor, entry->size, entry->directory, shared);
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
        return edited(
            files.write(path, names.bytes, op == FileOp::append ? Mode::append : Mode::replace));
    case FileOp::rename:
        return edited(files.rename(path, other));
    case FileOp::remove:
    case FileOp::rmdir:
        return edited(files.remove(path, op == FileOp::rmdir ? Kind::directory : Kind::file));
    case FileOp::remove_any:
        return edited(files.remove(path, Kind::any));
    case FileOp::open:
        return files.open(path, call.args[1], event.token(), Handle{call.args[0]})
            .transform(fs::opened);
    default:
        return std::unexpected(Status::unsupported);
    }
}
} // namespace services::fat32
