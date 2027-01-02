#pragma once
#include "files.hpp"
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
