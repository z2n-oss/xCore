#pragma once
#include "protocol/files.hpp"
#include "filesystem.hpp"

namespace services::fs {
static_assert(name_size <= abi::max_text);

[[nodiscard]] inline Result<Message> handle(FileSystem &files, const Message &request) {
    const auto op = FileOp(request.op);
    const auto *path = request.text;
    if (path[path_size - 1] || (request.length && op != FileOp::write && op != FileOp::append))
        return std::unexpected(Status::invalid);
    const auto edited = [](Status rc) -> Result<Message> {
        if (rc != Status::ok)
            return std::unexpected(rc);
        return {};
    };
    switch (op) {
    case FileOp::remove:
    case FileOp::rmdir:
        return edited(files.remove(path, op == FileOp::rmdir ? Type::directory : Type::file));
    case FileOp::create:
    case FileOp::mkdir:
        return edited(files.create(path, op == FileOp::mkdir ? Type::directory : Type::file));
    case FileOp::write:
    case FileOp::append:
        if (request.length > payload)
            return std::unexpected(Status::too_large);
        return edited(files.write(path,
                                  {reinterpret_cast<const u8 *>(path + path_size), request.length},
                                  op == FileOp::append ? Write::append : Write::replace));
    case FileOp::stat:
    case FileOp::list:
    case FileOp::read:
        break;
    default:
        return std::unexpected(Status::unsupported);
    }

    const auto offset = request.args[0];
    const auto item = op == FileOp::list ? files.list(path, offset) : files.inspect(path);
    if (!item)
        return std::unexpected(item.error());
    if (op == FileOp::read && item->type == Type::directory)
        return std::unexpected(Status::is_directory);
    Result<Message> out;
    if (op == FileOp::read) {
        const auto bytes = item->bytes;
        if (offset < bytes.size) {
            out->length = min(bytes.size - offset, abi::max_text);
            memcpy(out->text, bytes.data + offset, out->length);
        }
    } else if (item->name.size) {
        out->args[0] = item->type == Type::directory;
        out->args[1] = item->bytes.size;
        out->args[2] = item->next;
        out->length = item->name.size;
        for (usize i = 0; i < item->name.size; ++i)
            out->text[i] = item->name.data[i];
    }
    return out;
}
} // namespace services::fs
