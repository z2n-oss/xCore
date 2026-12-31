#pragma once
#include "guest.hpp"
#include <array>

namespace checks {
inline constexpr auto threadlife_fields =
    "populated,batches,targets,p50,p95,p99,create_p50,create_p95,create_p99,"
    "join_p50,join_p95,join_p99,seen_p50,seen_p95,seen_p99";

inline auto threadlife_sample(std::string_view text, uint64_t cpus, bool remote) {
    constexpr uint64_t samples = 256;
    const auto elapsed = field(text, " elapsed_tsc=");
    require(cpus >= 2 && cpus <= 8 && field(text, " cpus=") == cpus &&
                field(text, " target=") == (remote ? cpus - 1 : 0) &&
                field(text, " samples=") == samples && field(text, " probes=") == samples &&
                elapsed,
            "incomplete thread lifetime workload");
    const auto populated = field(text, " populated=");
    const auto batches = field(text, " batches=");
    const auto targets = field(text, " targets=");
    std::array<uint64_t, 15> values{populated, batches, targets};
    size_t at = 3;
    for (const auto *prefix : {" ", " create_", " join_", " seen_"}) {
        const auto key = std::string(prefix);
        const auto middle = field(text, key + "p50=");
        const auto high = field(text, key + "p95=");
        const auto tail = field(text, key + "p99=");
        require(middle && middle <= high && high <= tail, "unordered thread latency");
        values[at++] = middle;
        values[at++] = high;
        values[at++] = tail;
    }
    require(values[5] <= elapsed, "impossible thread lifetime");
    for (unsigned i = 3; i < 6; ++i)
        require(values[i + 3] < values[i] && values[i + 6] < values[i],
                "thread phase longer than lifetime");
    return values;
}

inline constexpr auto lifegroup_fields =
    "rounds,completed,min_progress,slowest_tsc,lifetimes_per_gtsc,p50,p95,p99,max_tsc";

inline auto lifegroup_sample(std::string_view text, uint64_t cpus) {
    const auto rounds = field(text, " rounds=");
    const auto completed = field(text, " completed=");
    const auto least = field(text, " min_progress=");
    const auto elapsed = field(text, " elapsed_tsc=");
    const auto slowest = field(text, " slowest_tsc=");
    const auto rate = field(text, " lifetimes_per_gtsc=");
    require(cpus >= 2 && cpus <= 8 && field(text, " cpus=") == cpus && rounds == 256 &&
                completed == cpus * rounds && least && least <= rounds && elapsed &&
                rate == completed * 1000000000ull / elapsed,
            "incomplete concurrent thread lifetimes");
    const auto lo = field(text, " p50=");
    const auto mid = field(text, " p95=");
    const auto hi = field(text, " p99=");
    const auto worst = field(text, " max_tsc=");
    require(lo && lo <= mid && mid <= hi && hi <= worst && worst <= slowest && slowest <= elapsed,
            "unordered concurrent thread latency");
    return std::array{rounds, completed, least, slowest, rate, lo, mid, hi, worst};
}
} // namespace checks
