#pragma once
#include "guest.hpp"
#include <array>

namespace checks {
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
