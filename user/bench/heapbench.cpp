#include "bench/lanes.hpp"
#include "bench/measure.hpp"
#include <utility>

namespace {
using namespace services;
using benchmark::Array;
using benchmark::Lane;
using benchmark::timestamp;

enum class Load { same, mixed, remote, pages, shifted };

constexpr u32 window = 16;
constexpr u32 iterations = 1024;

struct Allocation {
    u8 *address{};
    u32 bytes{};
    u8 tag{};

    bool acquire(u32 size, u8 value) {
        if (address)
            return false;
        address = static_cast<u8 *>(allocate_bytes(size));
        if (!address)
            return false;
        bytes = size;
        tag = value;
        address[0] = value;
        address[size - 1] = ~value;
        return true;
    }

    bool release() {
        if (!address || address[0] != tag || address[bytes - 1] != u8(~tag))
            return false;
        free_bytes(std::exchange(address, nullptr));
        return true;
    }

    ~Allocation() { free_bytes(address); }

    Allocation() = default;
    Allocation(const Allocation &) = delete;
    Allocation &operator=(const Allocation &) = delete;
};

struct alignas(64) WorkingSet {
    Allocation live[window];
    u64 begin{}, end{};
};

u32 size_for(Load mode, u32 lane, u32 n) {
    if (mode == Load::same)
        return 40;
    if (mode == Load::pages)
        return 1320;
    if (mode == Load::shifted)
        return 11 + (n * 239 + lane * 41) % 1601;
    constexpr u32 sizes[]{24, 80, 160, 360, 768};
    return sizes[(n + lane) % 5];
}

bool sample(Load mode, u32 lanes) {
    Array<WorkingSet> sets(lanes);
    Array<u64, 64> costs(usize(lanes) * iterations);
    if (!sets || !costs)
        return false;

    if (!benchmark::together(lanes, [&](Lane &lane) {
            auto &mine = sets[lane.id];
            auto *times = costs.data() + usize(lane.id) * iterations;
            auto allocate = [&](Allocation &a, u32 n) {
                return a.acquire(size_for(mode, lane.id, n), u8(lane.id + n));
            };
            // The steady-state traces keep live objects across replacements.
            if (mode != Load::remote)
                for (u32 j = 0; j < window; ++j)
                    if (!allocate(mine.live[j], j))
                        return lane.fail("warmup");
            if (!lane.meet())
                return false;

            mine.begin = timestamp();
            if (mode == Load::remote) {
                auto &previous = sets[(lane.id + lanes - 1) % lanes];
                for (u32 i = 0; i < iterations; i += window) {
                    for (u32 j = 0; j < window; ++j) {
                        const auto begin = timestamp();
                        if (!allocate(mine.live[j], i + j))
                            return lane.fail("allocate");
                        times[i + j] = timestamp() - begin;
                    }
                    if (!lane.meet())
                        return false;
                    for (u32 j = 0; j < window; ++j) {
                        const auto begin = timestamp();
                        if (!previous.live[j].release())
                            return lane.fail("transfer");
                        times[i + j] += timestamp() - begin;
                    }
                    if (!lane.meet())
                        return false;
                }
            } else {
                for (u32 i = 0; i < iterations; ++i) {
                    if (mode == Load::shifted && i == iterations / 2 &&
                        pin_cpu((lane.id + 1) % lanes) != Status::ok)
                        return lane.fail("migrate");
                    const auto begin = timestamp();
                    auto &slot = mine.live[i % window];
                    if (!slot.release() || !allocate(slot, i + window))
                        return lane.fail("replace");
                    times[i] = timestamp() - begin;
                }
            }
            mine.end = timestamp();
            return true;
        }))
        return false;
    u64 start = forever, end{}, worst{};
    for (auto &lane : sets) {
        start = min(start, lane.begin);
        end = max(end, lane.end);
        worst = max(worst, lane.end - lane.begin);
        if (mode != Load::remote)
            for (auto &a : lane.live)
                if (!a.release())
                    return false;
    }
    const auto count = usize(lanes) * iterations;
    const auto q = benchmark::percentiles(costs.data(), count);
    Text<200> summary;
    line(summary.append("HEAP PASS cpus=")
             .decimal(lanes)
             .append(" samples=")
             .decimal(count)
             .append(" elapsed_tsc=")
             .decimal(end - start)
             .append(" worst_lane=")
             .decimal(worst)
             .append(" p50=")
             .decimal(q.p50)
             .append(" p95=")
             .decimal(q.p95)
             .append(" p99=")
             .decimal(q.p99)
             .c_str());
    return true;
}
} // namespace

int app_main(const abi::Startup &startup) {
    const auto cpus = cpu_count();
    const benchmark::Affinity mask;
    if (cpus < 2 || !mask || pin_cpu(0) != Status::ok)
        return 1;
    ScopeExit restore{[&] { (void)mask.apply(); }};

    struct Case {
        const char *name;
        Load mode;
    };

    constexpr Case cases[] = {{"same", Load::same},
                              {"mixed", Load::mixed},
                              {"remote", Load::remote},
                              {"pages", Load::pages},
                              {"shifted", Load::shifted}};
    for (const auto &[name, mode] : cases)
        if (equal(name, startup.arguments()))
            return sample(mode, cpus) ? 0 : 1;
    return 1;
}
