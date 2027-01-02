#pragma once
#include "protocol/block.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <utility>

namespace services::block {
// One owner with idle rings. An exclusive exchange never dispatches a
// nested filesystem request. Every chunk shares the operation's deadline.
class Client {
    Handle port_;
    u64 sectors_, flags_;
    usize batch_;
    UniqueHandle buffer_;
    Mapping staging_;

    Client(Handle port, const Message &info)
        : port_(port), sectors_(info.args[0]), flags_(info.args[3]),
          batch_(min(info.args[2], page_size / sector_bytes)) {}

    Status prepare() {
        if (staging_)
            return Status::ok;
        auto region = create_memory(1);
        if (!region)
            return region.error();
        auto view = Mapping::map(region->get(), true);
        if (!view)
            return view.error();
        buffer_ = std::move(*region);
        staging_ = std::move(*view);
        return Status::ok;
    }

    Status exchange(u64 start, usize count, u8 *destination, const u8 *source, Deadline until) {
        if (!count || start >= sectors_ || count > sectors_ - start ||
            count > ~usize{} / sector_bytes || (!destination && !source))
            return Status::invalid;
        if (source && !writable())
            return Status::read_only;
        if (!until.remaining_ns())
            return Status::timeout;
        if (const auto rc = prepare(); rc != Status::ok)
            return rc;
        const auto op = source ? BlockOp::write : BlockOp::read;
        const auto rights = source ? Rights::read : Rights::read | Rights::write;
        while (count) {
            const auto chunk = min(count, batch_);
            const auto bytes = chunk * sector_bytes;
            if (source) {
                memcpy(staging_.data(), source, bytes);
                source += bytes;
            }
            const auto reply =
                request(port_, transfer(op, start, chunk), buffer_.get(), rights, until);
            if (reply.status != Status::ok || reply.message.args[0] != chunk) {
                // A cancelled ticket does not revoke a delivered mapping.
                // Never let a late read write into a subsequent operation.
                staging_.reset();
                buffer_.reset();
                return reply.status == Status::ok ? Status::invalid : reply.status;
            }
            if (destination) {
                memcpy(destination, staging_.data(), bytes);
                destination += bytes;
            }
            start += chunk;
            count -= chunk;
        }
        return Status::ok;
    }

  public:
    [[nodiscard]] static Result<Client> open(Handle port, Deadline until) {
        if (!port)
            return std::unexpected(Status::denied);
        auto info = request(port, message(BlockOp::info), {}, Rights::read, until);
        if (info.status != Status::ok)
            return std::unexpected(info.status);
        const auto &[capacity, bytes, batch, flags] = info.message.args;
        if (!capacity || bytes != sector_bytes || !batch || info.message.length)
            return std::unexpected(Status::invalid);
        return Client(port, info.message);
    }

    u64 capacity() const { return sectors_; }

    bool writable() const { return !(flags_ & read_only); }

    bool can_flush() const { return flags_ & block::flush; }

    // count is in sectors. A failed multi-chunk operation may have committed
    // a prefix. The caller decides how to recover, without automatic replay.
    [[nodiscard]] Status read(u64 sector, u8 *data, usize count, Deadline until) {
        return exchange(sector, count, data, nullptr, until);
    }

    [[nodiscard]] Status write(u64 sector, const u8 *data, usize count, Deadline until) {
        return exchange(sector, count, nullptr, data, until);
    }

    [[nodiscard]] Status flush(Deadline until) const {
        if (!can_flush())
            return Status::unsupported;
        return request(port_, message(BlockOp::flush), {}, Rights::read, until).status;
    }
};
} // namespace services::block
