#pragma once
#include "guest.hpp"
#include <array>
#include <vector>

namespace checks {
inline auto channel_sample(std::string_view text, uint64_t cpus, bool cross, bool grants = false,
                           bool fan_in = false) {
    const auto clients = fan_in ? cpus - 1 : cpus;
    const auto width = fan_in ? 4u : 16u;
    const auto samples = clients * 256;
    const auto elapsed = field(text, "elapsed_tsc=");
    const auto rate = field(text, "rpc_per_gtsc=");
    const auto completed = field(text, "completed=");
    if (grants || fan_in)
        require(field(text, "grants=") == (grants ? samples * width : 0),
                "incomplete grant workload");
    require(field(text, "cross=") == cross &&
                field(text, fan_in ? "clients=" : "pairs=") == clients &&
                field(text, "batch=") == width && field(text, "samples=") == samples &&
                completed == samples * width && (fan_in || field(text, "busy=") == cpus) &&
                elapsed && rate == completed * 1000000000ull / elapsed,
            "incomplete channel exchange");
    std::array sample{rate, field(text, "p50="), field(text, "p95="), field(text, "p99=")};
    require(sample[1] && sample[1] <= sample[2] && sample[2] <= sample[3],
            "unordered channel latencies");
    return sample;
}

inline constexpr const char *alias_groups[] = {
    "map",        "unmap",       "tiny_first", "tiny_hot",     "direct_first",
    "direct_hot", "radix_first", "radix_hot",  "sparse_first", "sparse_hot"};

inline constexpr const char *handle_groups[]{"create", "close"};
inline constexpr const char *reclaim_groups[]{"short", "dense", "mixed", "shared"};

inline constexpr const char *sparse_groups[]{"first", "remap", "hot", "hit", "map", "unmap"};

template <size_t N>
inline auto mapping_sample(std::string_view text, uint64_t cpus, const char *const (&groups)[N],
                           uint64_t maps = 768, const char *counter = "maps=") {
    require(field(text, counter) == cpus * maps && field(text, "elapsed_tsc="),
            "incomplete shared mappings");
    std::array<uint64_t, N * 3> sample{};
    unsigned pos = 0;
    for (auto name : groups) {
        const auto key = std::string(" ") + name;
        for (auto suffix : {"_p50=", "_p95=", "_p99="})
            sample[pos++] = field(text, key + suffix);
        require(sample[pos - 3] && sample[pos - 3] <= sample[pos - 2] &&
                    sample[pos - 2] <= sample[pos - 1],
                "unordered mapping latencies");
    }
    return sample;
}

inline auto alias_sample(std::string_view text, uint64_t cpus) {
    require(field(text, "offsets=") == 384, "missing alias offsets");
    return mapping_sample(text, cpus, alias_groups);
}

inline auto handle_sample(std::string_view text, uint64_t cpus) {
    return mapping_sample(text, cpus, handle_groups, 2048, "cycles=");
}

inline auto reclaim_sample(std::string_view text, uint64_t cpus) {
    require(field(text, "verified_pages=") == (64 + 3 * 256) * 64 * cpus,
            "incomplete reclaim report");
    return mapping_sample(text, cpus, reclaim_groups, 4 * 64);
}

inline auto sparse_sample(std::string_view text, uint64_t cpus) {
    require(field(text, "keys=") == 256 * cpus, "missing sparse keys");
    return mapping_sample(text, cpus, sparse_groups);
}

inline constexpr const char *target_fields[]{"batches",    "targets", "ipis",    "acks",
                                             "departures", "p50",     "p95",     "p99",
                                             "gap_n",      "gap_p50", "gap_p95", "gap_p99"};

inline auto target_sample(std::string_view text, uint64_t cpus) {
    require(field(text, "samples=") == 128 && field(text, "cases=") == cpus - 1 &&
                field(text, "elapsed_tsc="),
            "incomplete target sweep");
    std::vector<uint64_t> values;
    for (unsigned n = 1; n < cpus; ++n) {
        const auto pos = text.find("targets" + std::to_string(n) + " ");
        require(pos != text.npos, "missing target count");
        const auto row = text.substr(pos, text.find('\n', pos) - pos);
        std::array<uint64_t, std::size(target_fields)> counts;
        for (unsigned i = 0; i < counts.size(); ++i)
            counts[i] = field(row, std::string(" ") + target_fields[i] + "=");
        const auto &[batches, targets, ipis, acks, departed, lo, mid, hi, gaps, a, b, c] = counts;
        require(batches && batches <= 256 && batches <= ipis && ipis <= targets &&
                    targets <= n * batches && acks + departed == targets,
                "invalid shootdown counts");
        require(lo && lo <= mid && mid <= hi && gaps == (cpus - n - 1) * 128 &&
                    (gaps ? a && a <= b && b <= c : !(a || b || c)),
                "invalid target latency distribution");
        values.insert(values.end(), counts.begin(), counts.end());
    }
    return values;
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

inline auto unchanged_sample(std::string_view text) {
    require(field(text, "samples=") == 128 && field(text, "pages=") == 128 &&
                field(text, "elapsed_tsc="),
            "missing no-change samples");
    std::array<uint64_t, 15> values{};
    unsigned pos = 0;
    for (auto key : {"protect", "snapshot", "unmap"}) {
        for (auto suffix : {"_p50=", "_p95=", "_p99=", "_batches=", "_drains="})
            values[pos++] = field(text, std::string(key) + suffix);
        require(values[pos - 5] && values[pos - 5] <= values[pos - 4] &&
                    values[pos - 4] <= values[pos - 3],
                "invalid no-change percentiles");
    }
    return values;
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

inline auto transfer_sample(std::string_view text, uint64_t cpus) {
    require(field(text, "workers=") == 2 * cpus && field(text, "rounds=") == 256 &&
                field(text, "migrations=") == cpus * 1024,
            "incomplete affinity round trips");
    std::array times{field(text, "p50="), field(text, "p95="), field(text, "p99=")};
    require(times[0] && times[0] <= times[1] && times[1] <= times[2] && field(text, "elapsed_tsc="),
            "unordered affinity round trips");
    return times;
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
