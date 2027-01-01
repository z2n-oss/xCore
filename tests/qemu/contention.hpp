#pragma once
#include "guest.hpp"
#include <algorithm>
#include <array>
#include <vector>

namespace checks {
inline std::string check_population(Guest &guest) {
    const auto before = guest.command("stats");
    guest.expect("population",
                 "POPULATION PASS children=137 clients=274 local=24 waves=3 transfers=822");
    const auto idle = guest.command("stats");
    for (auto metric : {"processes=", "threads=", "regions=", "handles=", "in_flight="})
        require(field(idle, metric) == field(before, metric),
                std::string("population leaked ") + metric);
    return idle;
}

inline auto drain_sample(std::string_view text) {
    const std::array row{field(text, "p50="), field(text, "p95="), field(text, "p99=")};
    require(field(text, "samples=") == 128 && row[0] && row[0] <= row[1] && row[1] <= row[2] &&
                row[2] <= field(text, "elapsed_tsc="),
            "incomplete cancellation drain");
    return row;
}

inline auto async_sample(std::string_view name, std::string_view text, uint64_t cpus) {
    const uint64_t width = name.ends_with("1") ? 1 : name.ends_with("2") ? 2 : 4;
    const auto groups = (width == 4 ? cpus : 1) * 256;
    const auto expected = name.ends_with("mix") ? groups * 5 / 2 : groups * width;
    const auto elapsed = field(text, "elapsed_tsc=");
    const std::array row{field(text, "rpc_per_gtsc="), field(text, "frames="),
                         field(text, "enters="),       field(text, "p50="),
                         field(text, "p95="),          field(text, "p99=")};
    require(field(text, "completed=") == expected && elapsed &&
                row[0] == expected * 1000000000 / elapsed &&
                row[1] == (name.starts_with("async_scope") ? width * 2 - 1 : 0) &&
                row[2] >= groups && row[2] <= expected &&
                (!name.starts_with("async_call") || row[2] == expected) && row[3] &&
                row[3] <= row[4] && row[4] <= row[5],
            "incomplete asynchronous batch trace");
    return row;
}

inline auto heap_sample(std::string_view text, uint64_t cpus) {
    const std::array row{field(text, "samples="), field(text, "worst_lane="), field(text, "p50="),
                         field(text, "p95="), field(text, "p99=")};
    require(row[0] == cpus * 1024 && row[1] && row[1] <= field(text, "elapsed_tsc=") && row[2] &&
                row[2] <= row[3] && row[3] <= row[4],
            "incomplete allocator trace");

    return row;
}

inline auto channel_sample(std::string_view text, uint64_t cpus, bool cross, bool grants = false,
                           bool fan_in = false) {
    const auto clients = fan_in ? cpus - 1 : cpus;
    const auto width = fan_in ? 4u : 16u;
    const auto samples = clients * 256;
    const auto elapsed = field(text, "elapsed_tsc=");
    const auto rate = field(text, "rpc_per_gtsc=");
    const auto completed = field(text, "completed=");
    require(field(text, "grants=") == (grants ? samples * width : 0), "incomplete grant workload");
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

inline auto table_sample(std::string_view text) {
    std::array values{field(text, "dense_add="), field(text, "dense_drop="),
                      field(text, "sparse_add="), field(text, "sparse_drop="),
                      field(text, "share=")};
    uint64_t sum{};
    for (const auto cost : values) {
        require(cost, "missing page table timing");
        sum += cost;
    }
    require(field(text, "pages=") == 512 && field(text, "snapshots=") == 32 &&
                field(text, "elapsed_tsc=") == sum,
            "incorrect page table workload");
    return values;
}

inline auto stream_sample(std::string_view text) {
    const auto echo = field(text, "echo=");
    const auto tmpfs = field(text, "tmpfs=");
    require(field(text, "batch=") == 16 && echo == 32768 && tmpfs == 32768 &&
                field(text, "elapsed_tsc="),
            "incomplete service streams");
    return std::array{echo, tmpfs};
}

inline auto parallel_sample(std::string_view text, uint64_t cpus) {
    const auto snapshots = field(text, "snapshots=");
    const auto writes = field(text, "writes=");
    const auto echoes = field(text, "echoes=");
    require(field(text, "rounds=") == 16 && field(text, "pages=") == 256 &&
                snapshots == cpus * 16 && writes == snapshots * 256 && echoes == snapshots &&
                field(text, "elapsed_tsc="),
            "incomplete snapshot workload");
    return std::array{snapshots, writes, echoes};
}

inline void check_revocation(Guest &guest) {
    const auto text = guest.sample("vmparallel", "VMPARALLEL");
    require(field(text, "rounds=") == 16 && field(text, "threads=") == guest.cpus() * 4 &&
                field(text, "revoke=") == 14,
            "translation revocation mismatch");
}

inline void check_retirement(Guest &guest) {
    contains(guest.sample("retire", "RETIRE"), "rounds=12 joins=12 stops=12 replies=144");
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
        const auto key = std::string(name);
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
        const auto row = output_row(text, "targets" + std::to_string(n) + " ");
        std::array<uint64_t, std::size(target_fields)> counts;
        for (unsigned i = 0; i < counts.size(); ++i)
            counts[i] = field(row, std::string(target_fields[i]) + "=");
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
        const auto row = output_row(text, "contend op=" + std::string(op) + " ");
        require(field(row, "n=") == cpus * (op == "wake" ? 256 : 128), "missing samples");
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
    std::array precise{field(text, "p50_ns="), field(text, "p95_ns="), field(text, "p99_ns=")};
    require(std::ranges::is_sorted(precise), "unordered deadline lateness");
    for (size_t i = 0; i != precise.size(); ++i)
        require(precise[i] / 1'000'000 == delays[i], "deadline units disagree");
    return std::array{delays[0], delays[1], delays[2], precise[0], precise[1], precise[2]};
}

inline auto fine_sample(std::string_view text, uint64_t cpus) {
    std::array precise{field(text, "p50_ns="), field(text, "p95_ns="), field(text, "p99_ns=")};
    require(field(text, "cpus=") == cpus && field(text, "samples=") == 96 &&
                std::ranges::is_sorted(precise) && field(text, "elapsed_tsc="),
            "invalid sub-millisecond deadline sample");
    return precise;
}

inline auto timer_sample(std::string_view text) {
    const auto ns = field(text, "elapsed_ns=");
    const auto requested = field(text, "delay_ms=") * 1'000'000;
    const auto irqs = field(text, "irqs=");
    const auto stable = field(text, "stable=");
    require(requested && ns >= requested && irqs && stable <= 1 && field(text, "elapsed_tsc="),
            "invalid idle timer sample");
    return std::array{ns, irqs, stable};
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
    std::array times{field(text, shootdown ? "protect_p50=" : "p50="),
                     field(text, shootdown ? "protect_p95=" : "p95="),
                     field(text, shootdown ? "protect_p99=" : "p99=")};
    require(times[0] && times[0] <= times[1] && times[1] <= times[2] && field(text, "elapsed_tsc="),
            "unordered latency percentiles");
    return times;
}
} // namespace checks
