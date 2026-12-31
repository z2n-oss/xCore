#pragma once
#include "guest.hpp"
#include <array>

namespace checks {
inline constexpr auto interference_fields =
    "joins,min_joins,overlap,min_overlap,slowest_tsc,rpc_per_gtsc,p50,p95,p99,max_tsc";

inline auto interference_sample(std::string_view text, uint64_t cpus, bool churn) {
    constexpr uint64_t batches = 512, width = 16;
    const auto pairs = cpus < 4 ? 1 : (cpus - 2) / 2;
    const auto samples = pairs * batches;
    const auto completed = samples * width;
    const auto elapsed = field(text, " elapsed_tsc=");
    const auto rate = field(text, " rpc_per_gtsc=");
    require(cpus >= 2 && cpus <= 8 && field(text, " cpus=") == cpus &&
                field(text, " churn=") == churn && field(text, " pairs=") == pairs &&
                field(text, " batch=") == width && field(text, " samples=") == samples &&
                field(text, " completed=") == completed && elapsed &&
                rate == completed * 1000000000ull / elapsed,
            "incomplete interference workload");

    const auto joins = field(text, " joins=");
    const auto observed = field(text, " min_joins=");
    const auto overlap = field(text, " overlap=");
    const auto least = field(text, " min_overlap=");
    // A zero lower bound is meaningful evidence of a possible stalled lane.
    require(bool(joins) == churn && observed <= joins && (!least || observed >= 2) &&
                (!overlap || joins >= 2) && least <= batches - 2 && least * pairs <= overlap &&
                overlap <= least + (pairs - 1) * (batches - 2),
            "invalid retirement or overlap counts");

    const auto slowest = field(text, " slowest_tsc=");
    const auto lo = field(text, " p50=");
    const auto mid = field(text, " p95=");
    const auto hi = field(text, " p99=");
    const auto worst = field(text, " max_tsc=");
    require(lo && lo <= mid && mid <= hi && hi <= worst && worst <= slowest,
            "unordered interference latency");
    return std::array{joins, observed, overlap, least, slowest, rate, lo, mid, hi, worst};
}
} // namespace checks
