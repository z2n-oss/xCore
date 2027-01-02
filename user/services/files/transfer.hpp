#pragma once
#include "protocol/files.hpp"
#include <xc/events.hpp>
#include <xc/objects.hpp>
#include <xc/text.hpp>

namespace services::fs {
// Length always describes the text field. Larger binary operations carry
// a checked byte count and a borrowed transfer mapping.
[[nodiscard]] inline Result<Message> transfer(auto &files, auto key, const Message &request,
                                              Buffer shared = {}) {
    const auto op = FileOp(request.op);
    const auto offset = request.args[1];
    const auto count = request.args[2];
    const auto writing = op == FileOp::write_at || op == FileOp::append_at;
    if (count > INT64_MAX || bool(shared.data) != (count > abi::max_text) ||
        (shared.data && shared.size < count) ||
        request.length != (writing && !shared.data ? count : 0))
        return std::unexpected(Status::invalid);
    Message reply{};
    if (writing) {
        const auto *data = reinterpret_cast<const u8 *>(shared.data ? shared.data : request.text);
        auto written = files.write_at(key, offset, {data, count}, op == FileOp::append_at);
        if (!written)
            return std::unexpected(written.error());
        reply.args[0] = written->count;
        reply.args[1] = written->offset;
        return reply;
    }
    if (op != FileOp::read_at && (op != FileOp::extent || count))
        return std::unexpected(Status::invalid);
    auto *out = reinterpret_cast<u8 *>(shared.data ? shared.data : reply.text);
    const auto size =
        op == FileOp::extent ? files.extent(key) : files.read_at(key, offset, out, count);
    if (!size)
        return std::unexpected(size.error());
    reply.args[0] = *size;
    if (!shared.data && op == FileOp::read_at)
        reply.length = *size;
    return reply;
}

inline bool by_handle(FileOp op) {
    return op == FileOp::extent || op == FileOp::read_at || op == FileOp::write_at ||
           op == FileOp::append_at;
}

inline Result<Message> transfer_request(auto &files, auto key, const Event &event) {
    const auto &call = event.message;
    const auto op = FileOp(call.op);
    if (!event.memory)
        return fs::transfer(files, key, call);
    const auto count = call.args[2];
    if (count <= abi::max_text || count > INT64_MAX)
        return std::unexpected(Status::invalid);
    const auto access = op == FileOp::read_at ? Access::read_write : Access::read;
    auto page =
        Mapping::create({.length = align_up(count), .memory = event.memory, .access = access});
    if (!page)
        return std::unexpected(page.error());
    return fs::transfer(files, key, call, {page->data<char>(), page->size()});
}
} // namespace services::fs
