#pragma once
#include "services/files/transfer.hpp"
#include "filesystem.hpp"

namespace services::fs {
static_assert(sizeof(boot::Entry::name) <= name_size && name_size <= abi::max_text);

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
    case FileOp::sync:
        return Message{};
    case FileOp::rename:
        if (path[2 * path_size - 1])
            return std::unexpected(Status::invalid);
        return edited(files.rename(path, path + path_size));
    case FileOp::remove_any:
        return edited(files.remove(path));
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
    case FileOp::list: {
        Message page{};
        auto status = files.list(path, request.args[0], [&](View item, u64 next) {
            Entry row{.size = item.length, .directory = u8(item.type == Type::directory)};
            memcpy(row.name, item.name.data, item.name.size);
            memcpy(page.text + page.length, &row, sizeof(row));
            page.length += sizeof(row);
            if (page.length == entries_per_reply * sizeof(row)) {
                page.args[0] = next;
                return false;
            }
            return true;
        });
        if (status != Status::ok)
            return std::unexpected(status);
        return page;
    }
    case FileOp::stat:
    case FileOp::read:
        break;
    default:
        return std::unexpected(Status::unsupported);
    }

    Result<Message> out;
    if (op == FileOp::read) {
        const auto size =
            files.read(path, request.args[0], reinterpret_cast<u8 *>(out->text), sizeof(out->text));
        if (!size)
            return std::unexpected(size.error());
        out->length = *size;
        return out;
    }
    const auto item = files.inspect(path);
    if (!item)
        return std::unexpected(item.error());
    out->args[0] = item->type == Type::directory;
    out->args[1] = item->length;
    out->length = item->name.size;
    memcpy(out->text, item->name.data, item->name.size);
    return out;
}

} // namespace services::fs
