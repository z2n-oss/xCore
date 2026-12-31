#include "measure.hpp"
#include "client/console.hpp"
#include "protocol/echo.hpp"
#include <xc/thread.hpp>

namespace {
using namespace services;
constexpr unsigned samples = 1024;
constexpr unsigned yields = 4096;
constexpr u64 window_ms = 250;

bool batch(unsigned count) {
    EventLoop loop;
    auto ping = message(EchoOp::ping);
    for (unsigned i = 0; i < count; ++i) {
        ping.args[0] = i;
        if (!loop.post(service(Slot::echo), i, ping))
            return false;
    }
    u32 seen = 0;
    for (unsigned i = 0; i < count; ++i) {
        Event event;
        if (loop.wait(event, 2000) != Status::ok || event.status != Status::ok ||
            event.kind != Kind::response || event.cookie >= count ||
            event.message.args[0] != event.cookie || (seen & (1u << event.cookie)))
            return false;
        seen |= 1u << event.cookie;
    }
    return true;
}

bool latency() {
    u64 values[samples];
    for (unsigned i = 0; i < 64; ++i)
        if (!batch(1))
            return false;
    for (auto &value : values) {
        const auto start = benchmark::timestamp();
        if (!batch(1))
            return false;
        value = benchmark::timestamp() - start;
    }
    // Sort outside the timed interval and use nearest-rank percentiles.
    for (usize i = 1; i < samples; ++i) {
        const auto value = values[i];
        usize j = i;
        while (j && values[j - 1] > value) {
            values[j] = values[j - 1];
            --j;
        }
        values[j] = value;
    }
    const auto percentile = [&](unsigned p) { return values[(samples * p + 99) / 100 - 1]; };
    Text<150> output;
    output.append("ipc rtt_tsc n=")
        .decimal(samples)
        .append(" p50=")
        .decimal(percentile(50))
        .append(" p95=")
        .decimal(percentile(95))
        .append(" p99=")
        .decimal(percentile(99));
    line(output.c_str());
    return true;
}

bool throughput(unsigned size) {
    u64 count = 0;
    const auto start = clock_ms();
    u64 elapsed;
    do {
        for (unsigned i = 0; i < 64; i += size) {
            if (!batch(size))
                return false;
            count += size;
        }
        elapsed = clock_ms() - start;
    } while (elapsed < window_ms);
    Text<150> output;
    output.append("ipc batch=")
        .decimal(size)
        .append(" completed=")
        .decimal(count)
        .append(" guest_ms=")
        .decimal(elapsed)
        .append(" rpc_per_s=")
        .decimal(count * 1000 / elapsed);
    line(output.c_str());
    return true;
}

i32 peer(void *arg) {
    auto &ready = *static_cast<u32 *>(arg);
    __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) == 1)
        yield();
    for (unsigned i = 0; i < yields; ++i)
        yield();
    return 0;
}

bool switching() {
    u32 ready = 0;
    Thread other;
    if (other.start(peer, &ready, 1) != Status::ok)
        return false;
    while (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE))
        yield();
    const auto before = cpu_statistics(0);
    const auto start_ms = clock_ms();
    const auto start = benchmark::timestamp();
    __atomic_store_n(&ready, 2, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < yields; ++i)
        yield();
    const auto elapsed = benchmark::timestamp() - start;
    const auto interval_ms = clock_ms() - start_ms;
    const auto after = cpu_statistics(0);
    auto result = other.join();
    if (!before || !after || after->switches <= before->switches || !result || *result)
        return false;
    const auto switches = after->switches - before->switches;
    Text<152> output;
    output.append("scheduler cpu=0 yields_per_thread=")
        .decimal(yields)
        .append(" switches=")
        .decimal(switches)
        .append(" guest_ms=")
        .decimal(interval_ms)
        .append(" tsc_per_switch=")
        .decimal(elapsed / switches);
    line(output.c_str());
    return true;
}
} // namespace

int app_main(const abi::Startup &) {
    if (set_affinity(1) != Status::ok || cpu() != 0 || !latency() || !throughput(1) ||
        !throughput(abi::depth) || !switching()) {
        line("BENCH FAIL");
        return 1;
    }
    line("BENCH PASS");
    return 0;
}
