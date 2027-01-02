#pragma once
#include "files.hpp"
#include "file_io.hpp"
#include "protocol/echo.hpp"
#include <xc/async/executor.hpp>

namespace services {
namespace fs {
inline async::Task<Result<Metadata>> stat_async(auto &exec, const char *path, Deadline until = {}) {
    auto target = resolve(path);
    if (!target)
        co_return std::unexpected(target.error());
    PathCall call;
    if (auto rc = call.encode(FileOp::stat, *target); rc != Status::ok)
        co_return std::unexpected(rc);
    if (auto rc =
            co_await exec.exchange(target->port, call.call, until, call.handle.get(), call.rights);
        rc != Status::ok)
        co_return std::unexpected(rc);
    co_return metadata(call.call);
}

inline async::Task<Result<Transfer>> transfer_async(auto &exec, Handle port, Handle lease,
                                                    FileOp op, void *buffer, usize count,
                                                    u64 offset, Deadline until = {}) {
    TransferCall transfer(op, buffer, count, offset);
    if (auto rc = transfer.encode(lease); rc != Status::ok)
        co_return std::unexpected(rc);
    const auto rc = co_await exec.exchange(port, transfer.call, until, transfer.memory.get(),
                                           transfer.rights());
    if (rc != Status::ok)
        co_return std::unexpected(rc);
    co_return transfer.decode(transfer.call);
}
} // namespace fs

inline async::Task<Result<>> ping_async(auto &exec, u64 value, Deadline until = {}) {
    auto m = message(EchoOp::ping);
    m.args[0] = value;
    if (auto rc = co_await exec.exchange(service(Slot::echo), m, until); rc != Status::ok)
        co_return std::unexpected(rc);
    if (m.op != u32(EchoOp::ping) || m.length || m.args[0] != value)
        co_return std::unexpected(Status::invalid);
    co_return Result<>{};
}
} // namespace services
