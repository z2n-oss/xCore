#include "client/async.hpp"
#include "client/lifecycle.hpp"

using namespace services;

namespace {
async::Task<Result<int>> probe(auto &exec) {
    auto [directory, ping] =
        co_await async::join(fs::stat_async(exec, "/boot"), ping_async(exec, environment().pid));
    if (!directory || !directory->directory)
        co_return 1;
    co_return ping ? 0 : 2;
}
} // namespace

// Both checks share one submission. The manager observes completion
// through the ordinary exit event and can stop a blocked probe.
int app_main(const abi::Startup &) {
    EventLoop loop;
    async::Executor exec(loop);
    auto result = exec.run<3, 1024>([&] { return probe(exec); }, ClientEvents{});
    return result ? *result : 1;
}
