#pragma once
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/async/executor.hpp>
#include <xc/thread.hpp>

namespace benchmark::drain {
using namespace services;
using Work = async::Task<Result<>>;
using Driver = async::Executor<EventLoop>;

inline Work hold(Driver &exec, Handle port, Handle grant, Deadline alarm = {}) {
    Message request{};
    auto result = co_await exec.exchange(port, request, alarm, grant);
    if (result != Status::ok)
        co_return std::unexpected(result);
    co_return Result<>{};
}

inline Work ready() {
    co_return Result<>{};
}

inline Work withdraw(Driver &exec, Handle port, Handle grant) {
    auto [blocked, winner] =
        co_await async::join(hold(exec, port, grant), ready(), async::Finish::first);
    if (!winner || blocked != std::unexpected(Status::cancelled))
        co_return std::unexpected(Status::invalid);
    co_return Result<>{};
}

inline bool check() {
    auto endpoint = create_channel();
    auto memory = create_memory(1);
    if (!endpoint || !memory || cpu_count() < 2)
        return false;
    const auto port = endpoint->get(), grant = memory->get();
    EventLoop loop;
    Driver exec(loop);
    const auto before = statistics();
    Event stale;
    auto result = exec.run<3, 512>([&] { return withdraw(exec, port, grant); },
                                   [](const Event &, UniqueHandle) { return Status::invalid; });
    if (!result || loop.try_pop(stale))
        return false;

    // Migrate with a live ticket and transferred capability, then race a
    // successful reply against cancellation. Either way consume the CQ entry.
    auto send = [&] { return hold(exec, port, grant); };
    const auto self = thread_id();
    result = exec.run<1, 512>(send, [&](const Event &e, UniqueHandle attachment) {
        if (!e.token() || !attachment || !inspect(attachment.get()) || pin_cpu(1) != Status::ok ||
            cpu() != 1 || self != thread_id())
            return Status::invalid;
        auto child = fork_process();
        if (child && !*child)
            exit_process(90);
        if (child != std::unexpected(Status::busy) || reply(e.token()) != Status::ok)
            return Status::invalid;
        return Status::interrupted;
    });
    if (result != std::unexpected(Status::interrupted) || loop.try_pop(stale) ||
        pin_cpu(0) != Status::ok)
        return false;
    result = exec.run<1, 512>([&] { return hold(exec, port, grant, Deadline::after(2)); },
                              [](const Event &, UniqueHandle) { return Status::ok; });
    if (result != std::unexpected(Status::timeout) || loop.try_pop(stale))
        return false;

    constexpr unsigned count = 128;
    u64 times[count], sum = 0;
    for (auto &cost : times) {
        ReplyToken stale_token{};
        u64 start{};
        result = exec.run<1, 512>(send, [&](const Event &e, UniqueHandle attachment) {
            if (!e.token() || !attachment)
                return Status::invalid;
            stale_token = e.token();
            start = timestamp();
            return Status::cancelled;
        });
        cost = timestamp() - start;
        if (result != std::unexpected(Status::cancelled) || !start ||
            reply(stale_token) != Status::denied || loop.try_pop(stale))
            return false;
        sum += cost;
    }
    auto after = statistics();
    if (after.handles != before.handles || after.in_flight != before.in_flight ||
        after.memory_objects != before.memory_objects)
        return false;
    auto q = percentiles(times, count);
    Text<172> output;
    line(output.append("DRAIN PASS cpus=")
             .decimal(cpu_count())
             .append(" samples=")
             .decimal(count)
             .append(" elapsed_tsc=")
             .decimal(sum)
             .append(" p50=")
             .decimal(q.p50)
             .append(" p95=")
             .decimal(q.p95)
             .append(" p99=")
             .decimal(q.p99)
             .c_str());
    return true;
}
} // namespace benchmark::drain
