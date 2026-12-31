#pragma once
#include "guest.hpp"
#include "../../user/bench/ipc/holdout_trace.hpp"
#include <algorithm>
#include <array>

namespace checks {
inline constexpr auto holdout_fields =
    "profile,lanes,turns,completed,shared,busy,early_ppm,fairness_ppm,rpc_per_gtsc,p50,p95,p99,"
    "worst_lane_p99,max_tsc";

inline auto holdout_sample(std::string_view text, unsigned cpus, char profile) {
    require(cpus >= 2 && cpus <= holdout::capacity && profile >= 'a' && profile <= 'c',
            "invalid holdout inputs");
    const holdout::Trace trace{unsigned(profile - 'a' + 1), cpus};
    uint64_t count{}, shared{}, busy{}, worst{}, maximum{};
    uint64_t least = 1000000, slowest = UINT64_MAX, fastest{}, longest{};
    for (unsigned i = 0; i < trace.lanes(); ++i) {
        const auto end = text.find('\n');
        require(end != text.npos && text.starts_with("HOLDOUT LANE "), "missing holdout lane");
        const auto lane = text.substr(0, end);
        text.remove_prefix(end + 1);
        const auto plan = trace.offered(i);
        const auto early = field(lane, " early=");
        const auto ticks = field(lane, " ticks=");
        const auto p99 = field(lane, " p99=");
        const auto high = field(lane, " max_tsc=");
        require(field(lane, " lane=") == i && field(lane, " client=") == trace.client(i) &&
                    field(lane, " server=") == trace.server(i) &&
                    field(lane, " completed=") == plan.completed &&
                    field(lane, " shared=") == plan.shared && early <= plan.completed && p99 &&
                    p99 <= high && high <= ticks && ticks >= trace.turns(),
                "inconsistent holdout lane");
        const uint64_t rate = plan.completed * 1000000000ull / ticks;
        require(rate, "zero lane rate");
        least = std::min(least, early * 1000000 / plan.completed);
        slowest = std::min(slowest, rate);
        fastest = std::max(fastest, rate);
        longest = std::max(longest, ticks);
        worst = std::max(worst, p99);
        maximum = std::max(maximum, high);
        count += plan.completed;
        shared += plan.shared;
        busy += field(lane, " busy=");
    }
    const uint64_t elapsed = field(text, " elapsed_tsc=");
    const uint64_t rate = field(text, " rpc_per_gtsc=");
    const uint64_t fairness = field(text, " fairness_ppm=");
    require(text.starts_with("HOLDOUT PASS ") && field(text, " cpus=") == cpus &&
                field(text, " profile=") == trace.profile &&
                field(text, " lanes=") == trace.lanes() &&
                field(text, " turns=") == trace.turns() && field(text, " completed=") == count &&
                field(text, " shared=") == shared && field(text, " busy=") == busy &&
                field(text, " early_ppm=") == least && fairness == slowest * 1000000 / fastest &&
                elapsed >= longest && rate == count * 1000000000 / elapsed,
            "inconsistent holdout distribution");
    const auto lo = field(text, " p50=");
    const auto mid = field(text, " p95=");
    const auto hi = field(text, " p99=");
    require(lo && lo <= mid && mid <= hi && hi <= worst &&
                field(text, " worst_lane_p99=") == worst && field(text, " max_tsc=") == maximum,
            "invalid holdout tail");
    return std::array<uint64_t, 14>{
        trace.profile, trace.lanes(), trace.turns(), count, shared, busy,
        least,         fairness,      rate,          lo,    mid,    hi,
        worst,         maximum};
}
} // namespace checks
