#pragma once
#include "guest.hpp"
#include <array>

namespace checks {
inline auto channel_sample(std::string_view text, uint64_t cpus, bool cross) {
    const auto elapsed = field(text, "elapsed_tsc=");
    const auto rate = field(text, "rpc_per_gtsc=");
    const auto completed = field(text, "completed=");
    require(field(text, "cross=") == cross && field(text, "pairs=") == cpus &&
                field(text, "batch=") == 16 && field(text, "samples=") == cpus * 256 &&
                completed == cpus * 4096 && field(text, "busy=") == cpus && elapsed &&
                rate == completed * 1000000000ull / elapsed,
            "incomplete private channels");
    std::array sample{rate, field(text, "p50="), field(text, "p95="), field(text, "p99=")};
    require(sample[1] && sample[1] <= sample[2] && sample[2] <= sample[3],
            "unordered channel latencies");
    return sample;
}

inline constexpr const char *alias_groups[] = {
    "map",        "unmap",       "tiny_first", "tiny_hot",     "direct_first",
    "direct_hot", "radix_first", "radix_hot",  "sparse_first", "sparse_hot"};

inline auto alias_sample(std::string_view text, uint64_t cpus) {
    require(field(text, "offsets=") == 384 && field(text, "maps=") == cpus * 768 &&
                field(text, "elapsed_tsc="),
            "incomplete shared mappings");
    std::array<uint64_t, std::size(alias_groups) * 3> sample{};
    unsigned pos = 0;
    for (auto name : alias_groups) {
        const auto key = std::string(" ") + name;
        for (auto suffix : {"_p50=", "_p95=", "_p99="})
            sample[pos++] = field(text, key + suffix);
        require(sample[pos - 3] && sample[pos - 3] <= sample[pos - 2] &&
                    sample[pos - 2] <= sample[pos - 1],
                "unordered alias latencies");
    }
    return sample;
}

// Validate complete attempts and the three nearest-rank distributions
// even when the caller is running a functional test without saving CSV.
inline auto contention_sample(std::string_view text, uint64_t cpus) {
    require(field(text, "batch=") == 16 && field(text, "echo=") == cpus * 2048 &&
                field(text, "yields=") == cpus * 2048 && field(text, "wakes=") == cpus * 256,
            "incomplete contention workload");
    std::array<uint64_t, 13> results{field(text, "busy="), field(text, "ipc_tsc="),
                                     field(text, "yield_tsc="), field(text, "wake_tsc=")};
    require(results[1] && results[2] && results[3] &&
                results[1] + results[2] + results[3] == field(text, "elapsed_tsc="),
            "inconsistent contention timing");
    unsigned i = 4;
    for (std::string_view op : {"ipc", "yield16", "wake"}) {
        const auto pos = text.find("contend op=" + std::string(op) + " ");
        require(pos != text.npos, "no latency distribution");
        auto row = text.substr(pos);
        row = row.substr(0, row.find('\n'));
        require(field(row, " n=") == cpus * (op == "wake" ? 256 : 128), "missing samples");
        auto p50 = field(row, "p50=");
        auto p95 = field(row, "p95=");
        auto p99 = field(row, "p99=");
        require(p50 && p50 <= p95 && p95 <= p99, "unordered contention percentiles");
        results[i++] = p50;
        results[i++] = p95;
        results[i++] = p99;
    }
    return results;
}

inline auto relay_sample(std::string_view text, uint64_t cpus) {
    require(field(text, "rounds=") == 256 && field(text, "groups=") == cpus / 2 &&
                field(text, "waits=") == cpus * 256 && field(text, "wakes=") == cpus * 256 &&
                field(text, "timeouts=") == cpus && field(text, "elapsed_tsc="),
            "incomplete cross-process waits");
    std::array times{field(text, "retries="), field(text, "p50="), field(text, "p95="),
                     field(text, "p99=")};
    require(times[1] && times[1] <= times[2] && times[2] <= times[3], "unordered relay latencies");
    return times;
}

inline auto deadline_sample(std::string_view text, uint64_t cpus) {
    require(field(text, "rounds=") == 24 && field(text, "sleeps=") == cpus * 12 &&
                field(text, "timeouts=") == cpus * 12 && field(text, "migrations=") == cpus * 2 &&
                field(text, "elapsed_tsc="),
            "incomplete deadline workload");
    std::array delays{field(text, "p50_ms="), field(text, "p95_ms="), field(text, "p99_ms=")};
    require(delays[0] <= delays[1] && delays[1] <= delays[2], "unordered deadline lateness");
    return delays;
}

inline auto dispatch_sample(std::string_view text, uint64_t cpus, bool shootdown) {
    if (shootdown)
        require(field(text, "samples=") == 256 && field(text, "ranges=") == 20 &&
                    field(text, "cow_rounds=") == 32,
                "incomplete shootdown workload");
    else
        require(field(text, "workers=") == 2 * cpus && field(text, "rounds=") == 1024 &&
                    field(text, "completed=") == cpus * 2048 &&
                    field(text, "handoffs=") == cpus * 2048 &&
                    field(text, "yields=") >= cpus * 2048,
                "incomplete handoff workload");
    std::array times{field(text, "p50="), field(text, "p95="), field(text, "p99=")};
    require(times[0] && times[0] <= times[1] && times[1] <= times[2] && field(text, "elapsed_tsc="),
            "unordered latency percentiles");
    return times;
}
} // namespace checks
