#pragma once
#include "protocol/files.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/objects.hpp>

namespace services::fs {
struct Transfer {
    usize count;
    u64 offset;
};

// Keep the mapping and handle with the submitted operation through its
// terminal event. A write, including append, reaches the server once.
class TransferCall {
    FileOp operation_;
    void *buffer_;
    usize count_;
    u64 offset_;

    bool reading() const { return operation_ == FileOp::read_at; }

  public:
    Message call{};
    UniqueHandle memory;
    Mapping mapping;

    TransferCall(FileOp op, void *buffer, usize count, u64 offset)
        : operation_(op), buffer_(buffer), count_(count), offset_(offset) {}

    Rights rights() const { return reading() ? Rights::read | Rights::write : Rights::read; }

    [[nodiscard]] Status encode(Handle lease) {
        if (!lease || count_ > INT64_MAX || offset_ > INT64_MAX ||
            (!reading() && operation_ != FileOp::write_at && operation_ != FileOp::append_at))
            return Status::invalid;
        if (count_ && !buffer_)
            return Status::fault;
        call = message(operation_);
        call.args[0] = lease.value;
        call.args[1] = offset_;
        call.args[2] = count_;
        if (count_ > abi::max_text) {
            const auto bytes = align_up(count_);
            auto object = create_memory(bytes / page_size);
            if (!object)
                return object.error();
            auto view = Mapping::create({.length = bytes, .memory = object->get()});
            if (!view)
                return view.error();
            memory = std::move(*object);
            mapping = std::move(*view);
        } else if (!reading()) {
            call.length = count_;
        }
        if (!reading() && count_)
            memcpy(mapping ? mapping.data<char>() : call.text, buffer_, count_);
        return Status::ok;
    }

    [[nodiscard]] Result<Transfer> decode(const Message &response) const {
        const auto count = response.args[0];
        const auto offset = operation_ == FileOp::append_at ? response.args[1] : offset_;
        if (count > count_ || count > INT64_MAX || offset > INT64_MAX - count ||
            response.length > sizeof(response.text) || (reading() && count && !buffer_) ||
            bool(mapping) != (count_ > abi::max_text) ||
            response.length != (reading() && !mapping ? count : 0))
            return std::unexpected(Status::invalid);
        if (reading() && count)
            memcpy(buffer_, mapping ? mapping.data<char>() : response.text, count);
        return Transfer{count, offset};
    }
};

[[nodiscard]] inline Result<Transfer> transfer(Handle port, Handle lease, FileOp op, void *buffer,
                                               usize count, u64 offset) {
    TransferCall transfer(op, buffer, count, offset);
    const auto status = transfer.encode(lease);
    if (status != Status::ok)
        return std::unexpected(status);
    const auto result = request(port, transfer.call, transfer.memory.get(), transfer.rights());
    if (result.status != Status::ok)
        return std::unexpected(result.status);
    return transfer.decode(result.message);
}

[[nodiscard]] inline Result<u64> extent(Handle port, Handle lease) {
    auto call = message(FileOp::extent);
    call.args[0] = lease.value;
    const auto result = request(port, call);
    if (result.status != Status::ok)
        return std::unexpected(result.status);
    if (result.message.length || result.message.args[0] > INT64_MAX)
        return std::unexpected(Status::too_large);
    return result.message.args[0];
}

[[nodiscard]] inline Status clear(Handle port, Handle lease) {
    auto call = message(FileOp::clear);
    call.args[0] = lease.value;
    return request(port, call).status;
}
} // namespace services::fs
