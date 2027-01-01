#pragma once
#include "files.hpp"
#include "protocol/echo.hpp"
#include <xc/async/executor.hpp>

namespace services {
namespace fs {
inline async::Task<Result<Entry>> stat_async(auto &exec, const char *path, Deadline until = {}) {
    auto m = encode(FileOp::stat, path, 0);
    if (!m)
        co_return std::unexpected(m.error());
    if (auto rc = co_await exec.exchange(service(Slot::filesystem), *m, until); rc != Status::ok)
        co_return std::unexpected(rc);
    co_return decode_entry(*m, 0, false);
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
