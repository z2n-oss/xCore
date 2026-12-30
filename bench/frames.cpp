#include "../kernel/index/atomic_frames.hpp"
#include "../kernel/index/cached_frames.hpp"
#include "../kernel/index/frames.hpp"
#include <xc/detail/bytes.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <random>
#include <sched.h>
#include <set>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

[[noreturn]] void kernel::panic(const char *reason) {
    std::fprintf(stderr, "frame check failed: %s\n", reason);
    std::abort();
}

namespace {
using namespace xc;
using namespace kernel::index;
using Random = std::mt19937_64;
constexpr unsigned frames = 1 << 20;
constexpr unsigned cpus = 8;
constexpr unsigned band = 64;

void check(bool condition, const char *message) {
    if (!condition)
        kernel::panic(message);
}

// Keep the actual owner unique even when every lane requests arena zero.
template <class Map>
concept CpuCache = requires(Map &map) {
    map.take(0, 0);
    map.give(0, 0);
};

template <class Map> unsigned request(Map &map, unsigned cpu, unsigned preferred) {
    if constexpr (CpuCache<Map>)
        return map.take(cpu, preferred);
    return map.take(preferred);
}

template <class Map> bool offer(Map &map, unsigned cpu, unsigned frame) {
    if constexpr (CpuCache<Map>)
        return map.give(frame, cpu);
    return map.give(frame);
}

template <unsigned N, unsigned A, unsigned B, class Map> void sequential(Random &random) {
    Map map;
    std::set<unsigned> free[A];
    unsigned count = 0;
    auto give = [&](unsigned frame) {
        const auto fresh = free[frame / B % A].insert(frame).second;
        check(offer(map, random() % A, frame) == fresh, "duplicate or missing return");
        count += fresh;
    };
    auto take = [&](unsigned cpu) {
        const auto actual = map.take(cpu);
        for (unsigned i = 0; i < A; ++i) {
            auto &home = free[(cpu + i) % A];
            if (!home.empty()) {
                if constexpr (!CpuCache<Map>)
                    check(actual == *home.begin(), "lowest free frame");
                check(home.erase(actual) == 1, "wrong arena or unknown frame");
                --count;
                return;
            }
        }
        check(actual == N, "true exhaustion");
    };
    check(!map.give(N) && !map.give(~0u), "out-of-range return");
    for (auto frame : {0u, N / 2, N - 1, N - 1})
        give(frame);
    for (unsigned i = 0; i != 12000; ++i) {
        const unsigned cpu = random() % A;
        if (random() % 5 < 3)
            give(random() % N);
        else
            take(cpu);
        check(map.size() == count && map.under_pressure(cpu, count) &&
                  (!count || !map.under_pressure(cpu, count - 1)),
              "quiescent count and reserve");
    }
    for (auto left = count; left; --left)
        take(random() % A);
    take(0);
    check(!map.size(), "drain");
}

// Stop exactly one updater between two atomic operations. Other workers
// must be able to allocate, detect exhaustion and repair stale hints.
struct Pause {
    static inline thread_local Pause *current{};
    FrameStep step;
    std::atomic<unsigned> state{};

    static void pause(FrameStep at) {
        auto *gate = current;
        if (gate && gate->step == at) {
            current = nullptr;
            gate->state.store(1);
            gate->state.notify_one();
            gate->state.wait(1);
        }
    }

    template <class F> auto start(F operation) {
        std::jthread thread([this, operation] {
            current = this;
            operation();
        });
        state.wait(0);
        return thread;
    }

    void finish(std::jthread &thread) {
        state.store(2);
        state.notify_one();
        thread.join();
    }
};

template <bool Lazy> void stalled() {
    using Map = AtomicFrameMap<frames, 1, 64, Lazy, Pause>;
    {
        Map map;
        Pause giver{FrameStep::credited};
        auto offer = giver.start([&] { check(map.give(1), "early credit"); });
        check(map.take(0) == frames, "unpublished credit");
        Pause scanner{FrameStep::scanning};
        auto scan = scanner.start([&] { check(map.take(0) == 1, "release behind scanner"); });
        giver.finish(offer);
        scanner.finish(scan);
        check(!map.size() && map.take(0) == frames, "credited frame accounted");
    }
    {
        Map map;
        Pause giver{FrameStep::published};
        auto offer = giver.start([&] { check(map.give(frames - 1), "visible leaf"); });
        check(map.take(0) == frames - 1 && !map.size(), "hidden high frame");
        giver.finish(offer);
        check(map.give(frames - 2) && map.take(0) == frames - 2 && !map.size(),
              "stale positive hint");
    }
    {
        Map map;
        check(map.give(2), "seed claim");
        Pause claimant{FrameStep::claimed};
        auto take = claimant.start([&] { check(map.take(0) == 2, "claim before debit"); });
        check(map.take(0) == frames && map.give(7) && map.take(0) == 7,
              "independent claim with deferred debit");
        claimant.finish(take);
        check(!map.size(), "both claims accounted");
    }
    {
        Map map;
        check(map.give(3) && map.give(4096), "seed removal");
        Pause removal{FrameStep::retired};
        unsigned next = 0;
        auto take = removal.start([&] {
            check(map.take(0) == 3, "claim before removal");
            if constexpr (Lazy)
                next = map.take(0);
        });
        check(map.give(4), "return during removal");
        removal.finish(take);
        if constexpr (!Lazy)
            next = map.take(0);
        check((next == 4 || next == 4096) && map.take(0) == 4100 - next && !map.size(),
              "removal hid a returned frame");
    }
}

template <class Map> void duplicates() {
    Map map;
    std::atomic<unsigned> wins{};
    std::barrier phase(cpus);
    std::jthread workers[cpus];
    for (unsigned cpu = 0; cpu < cpus; ++cpu) {
        workers[cpu] = std::jthread([&, cpu] {
            for (unsigned round = 0; round < 96; ++round) {
                auto frame = frames - 1 - round;
                if (offer(map, cpu, frame))
                    ++wins;
                phase.arrive_and_wait();
                if (!cpu) {
                    check(wins.exchange(0) == 1 && map.size() == 1 && map.take(cpu) == frame &&
                              map.take(cpu) == frames && !map.size(),
                          "duplicate release raced");
                }
                phase.arrive_and_wait();
            }
        });
    }
}

template <class Map> void concurrent() {
    constexpr unsigned batch = 256;
    Map map;
    unsigned held[cpus][batch]{};
    std::barrier phase(cpus);
    for (unsigned i = 0; i < cpus * batch; ++i)
        check(map.give(frames - 1 - i), "high band setup");
    std::jthread workers[cpus];
    for (unsigned cpu = 0; cpu < cpus; ++cpu) {
        workers[cpu] = std::jthread([&, cpu] {
            for (unsigned round = 0; round < 12; ++round) {
                for (auto &frame : held[cpu]) {
                    frame = request(map, cpu, round % 2 ? 0 : cpu);
                    check(frame >= frames - cpus * batch && frame < frames, "allocation range");
                    if (!(round % 2))
                        check(frame / band % cpus == cpu, "local arena");
                }
                phase.arrive_and_wait();
                check(!map.size() && map.take(cpu) == frames, "parallel exhaustion");
                phase.arrive_and_wait();
                for (auto frame : held[(cpu + 1) % cpus])
                    check(offer(map, cpu, frame), "cross-lane release");
                phase.arrive_and_wait();
                check(map.size() == cpus * batch, "cross-lane accounting");
                phase.arrive_and_wait();
            }
        });
    }
}

template <class Map> void churn(bool sparse) {
    Map map;
    // All keys share one arena. There is always at least one unclaimed
    // frame when a worker starts its next request, even mid-turnover.
    const auto stride = sparse ? frames / cpus : 1;
    std::atomic<unsigned> held[cpus]{};
    unsigned payload[cpus]{};
    for (unsigned i = 0; i < cpus; ++i)
        check(map.give(i * stride), "churn setup");
    constexpr unsigned iterations = 4096;
    {
        std::barrier phase(cpus);
        std::jthread workers[cpus];
        for (unsigned cpu = 0; cpu < cpus; ++cpu) {
            workers[cpu] = std::jthread([&, cpu] {
                phase.arrive_and_wait();
                for (unsigned n = 0; n < iterations; ++n) {
                    auto frame = request(map, cpu, 0);
                    const auto id = frame / stride;
                    check(frame % stride == 0 && id < cpus, "lost or foreign frame");
                    check(!held[id].exchange(cpu + 1, std::memory_order_relaxed),
                          "concurrent owners");
                    // Ordinary accesses rely on the map's release/acquire
                    // handoff, including when other bits change meanwhile.
                    ++payload[id];
                    check(held[id].exchange(0, std::memory_order_relaxed) == cpu + 1,
                          "owner changed");
                    check(offer(map, cpu, frame), "churn release");
                    if constexpr (CpuCache<Map>)
                        check(map.under_pressure(cpu, cpus), "cache transfer counted twice");
                }
            });
        }
    }
    check(map.size() == cpus, "churn count");
    unsigned total = 0;
    bool seen[cpus]{};
    for (unsigned i = 0; i < cpus; ++i) {
        const auto frame = map.take(0);
        auto id = frame / stride;
        check(frame % stride == 0 && id < cpus && !seen[id], "churn drain");
        seen[id] = true;
        total += payload[id];
    }
    check(total == cpus * iterations && !map.size(), "handoff payload");
}

using Locked = FrameMap<frames, cpus, band>;
using Eager = AtomicFrameMap<frames, cpus, band, false>;
using Lazy = AtomicFrameMap<frames, cpus, band, true>;
using Cache32 = CachedFrameMap<frames, cpus, band, 32>;
using Cache64 = CachedFrameMap<frames, cpus, band, 64>;

template <class Map> void borrow() {
    Map map;
    // Every free frame belongs to CPU zero. The owner remains inactive
    // while another CPU drains both the cold store and its final hot bit.
    for (unsigned i = 0; i < 3 * band; ++i) {
        const auto frame = i / band * band * cpus + i % band;
        check(map.give(frame, 0) && !map.give(frame, 1), "duplicate cached return");
    }
    bool seen[3 * band]{};
    for (unsigned remaining = 3 * band; remaining; --remaining) {
        check(map.size() == remaining && !map.under_pressure(1, remaining - 1) &&
                  map.under_pressure(1, remaining),
              "borrowable reserve");
        auto frame = map.take(1);
        auto id = frame / (band * cpus) * band + frame % band;
        check(frame / band % cpus == 0 && id < 3 * band && !seen[id], "duplicate or missing steal");
        seen[id] = true;
    }
    check(!map.size() && map.take(1) == frames && map.take(0) == frames, "last hot bit stolen");
}

template <class Map> void verify() {
    Random random(42);
    sequential<frames, cpus, band, Map>(random);
    duplicates<Map>();
    concurrent<Map>();
    churn<Map>(false);
    churn<Map>(true);
    if constexpr (CpuCache<Map>)
        borrow<Map>();
}

void verify_all() {
    Random random(42);
    sequential<3, 3, 1, AtomicFrameMap<3, 3, 1>>(random);
    sequential<255, 3, 5, AtomicFrameMap<255, 3, 5>>(random);
    sequential<frames, 1, band, AtomicFrameMap<frames, 1, band>>(random);
    sequential<3, 3, 1, CachedFrameMap<3, 3, 1>>(random);
    sequential<255, 3, 5, CachedFrameMap<255, 3, 5>>(random);
    stalled<false>();
    stalled<true>();
    verify<Locked>();
    verify<Eager>();
    verify<Lazy>();
    verify<Cache32>();
    verify<Cache64>();
}

// Match user/parallel.cpp's batch shape. Only the allocator, the named
// page operations and synchronization are measured, never thread startup,
// map population or the rest of the fault path.
constexpr unsigned rounds = 16;
constexpr unsigned batch = 256;
constexpr unsigned samples = 9;
constexpr unsigned base = cpus * band * 2;
constexpr unsigned ordinary = 32768;

enum class Workload { local, cross, shared, churn, pressure, zero, copy };

struct Scenario {
    Workload work;
    const char *name;

    unsigned population(unsigned threads) const {
        if (work == Workload::pressure)
            return threads * batch;
        return work == Workload::churn ? threads : ordinary;
    }

    unsigned calls(unsigned threads) const {
        return threads * rounds * (2 * batch + (work == Workload::pressure ? 2 : 0));
    }
};

constexpr Scenario scenarios[]{{Workload::local, "local"},       {Workload::cross, "cross"},
                               {Workload::shared, "shared"},     {Workload::churn, "churn"},
                               {Workload::pressure, "pressure"}, {Workload::zero, "local-zero"},
                               {Workload::copy, "local-copy"}};

using Pins = std::vector<unsigned>;

Pins select_cpus() {
    cpu_set_t allowed;
    check(sched_getaffinity(0, sizeof(allowed), &allowed) == 0, "read CPU affinity");
    // Prefer distinct physical cores before using their SMT siblings.
    Pins primary, secondary;
    std::set<std::string> cores;
    for (unsigned i = 0; i < CPU_SETSIZE; ++i) {
        if (!CPU_ISSET(i, &allowed))
            continue;
        std::ifstream path("/sys/devices/system/cpu/cpu" + std::to_string(i) +
                           "/topology/thread_siblings_list");
        std::string group;
        if (!(path >> group) || cores.insert(group).second)
            primary.push_back(i);
        else
            secondary.push_back(i);
    }
    primary.insert(primary.end(), secondary.begin(), secondary.end());
    std::fprintf(stderr, "Host CPU order");
    for (auto cpu : primary)
        std::fprintf(stderr, " %u", cpu);
    std::fprintf(stderr, "\n");
    return primary;
}

void pin(unsigned cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    check(sched_setaffinity(0, sizeof(set), &set) == 0, "pin worker");
}

struct Control {};

struct alignas(page_size) Page {
    u8 bytes[page_size];
};

class Team {
    using Clock = std::chrono::steady_clock;

    struct alignas(64) Lane {
        unsigned held[batch];
        Clock::time_point start, end;
    };

    unsigned width_;
    Lane lanes_[cpus]{};
    std::barrier<> dispatch_, phase_;
    std::vector<Page> input_, output_;
    Workload work_{};
    void *map_{};
    void (*job_)(Team &, unsigned){};
    std::jthread workers_[cpus];

    template <class Map> void exercise(unsigned cpu) {
        constexpr bool measure = !__is_same(Map, Control);
        auto &map = *static_cast<Map *>(map_);
        const bool pressure = work_ == Workload::pressure;
        const bool immediate = work_ == Workload::churn;
        const bool shared = immediate || pressure || work_ == Workload::shared;
        const bool cross = pressure || work_ == Workload::cross;
        const unsigned home = shared ? 0 : cpu;
        auto &held = lanes_[cpu].held;
        auto &returned = lanes_[cross ? (cpu + 1) % width_ : cpu].held;
        for (unsigned round = 0; round < rounds; ++round) {
            if constexpr (measure) {
                for (unsigned i = 0; i < batch; ++i) {
                    auto frame = request(map, cpu, home);
                    check(frame < frames, "early exhaustion");
                    if (immediate) {
                        check(offer(map, cpu, frame), "immediate release");
                        continue;
                    }
                    held[i] = frame;
                    if (work_ == Workload::zero || work_ == Workload::copy) {
                        // Compact the bands of CPUs outside this trial.
                        const auto offset = frame - base;
                        const auto slot =
                            offset / (cpus * band) * width_ * band + offset % (cpus * band);
                        check(slot < output_.size() && frame / band % cpus == cpu,
                              "locality for page operations");
                        auto *p = output_[slot].bytes;
                        if (work_ == Workload::zero)
                            detail::fill_bytes(p, 0, page_size);
                        else
                            detail::copy_forward(p, input_[cpu * batch + i].bytes, page_size);
                    }
                }
            }
            phase_.arrive_and_wait();
            if (pressure) {
                if constexpr (measure)
                    check(request(map, cpu, home) == frames &&
                              map.under_pressure(home, width_ * batch / 32),
                          "pressure observation");
                phase_.arrive_and_wait();
            }
            if constexpr (measure)
                if (!immediate)
                    for (auto frame : returned)
                        check(offer(map, cpu, frame), "batch release");
            phase_.arrive_and_wait();
        }
    }

  public:
    Team(unsigned width, const Pins &pins)
        : width_(width), dispatch_(width + 1), phase_(width), input_(width * batch),
          output_(width * batch) {
        detail::fill_bytes(input_.data(), 0xad, input_.size() * page_size);
        detail::fill_bytes(output_.data(), 0xef, output_.size() * page_size);
        for (unsigned i = 0; i < width; ++i) {
            workers_[i] = std::jthread([this, i, host = pins[i]] {
                pin(host);
                for (;;) {
                    dispatch_.arrive_and_wait();
                    if (!job_)
                        return;
                    lanes_[i].start = Clock::now();
                    job_(*this, i);
                    lanes_[i].end = Clock::now();
                    dispatch_.arrive_and_wait();
                }
            });
        }
    }

    ~Team() {
        job_ = nullptr;
        dispatch_.arrive_and_wait();
    }

    template <class Map> u64 run(Map &map, Scenario scenario) {
        work_ = scenario.work;
        map_ = &map;
        job_ = [](Team &team, unsigned cpu) { team.exercise<Map>(cpu); };
        dispatch_.arrive_and_wait();
        dispatch_.arrive_and_wait();
        auto first = lanes_[0].start;
        auto last = lanes_[0].end;
        for (unsigned i = 1; i < width_; ++i) {
            first = std::min(first, lanes_[i].start);
            last = std::max(last, lanes_[i].end);
        }
        if constexpr (!__is_same(Map, Control)) {
            check(map.size() == scenario.population(width_), "post-trial free count");
            if (work_ == Workload::zero || work_ == Workload::copy) {
                auto expected = work_ == Workload::zero ? 0 : 0xad;
                for (const auto &page : output_)
                    check(page.bytes[0] == expected && page.bytes[page_size - 1] == expected,
                          "page contents");
            }
        }
        return std::chrono::duration_cast<std::chrono::nanoseconds>(last - first).count();
    }
};

template <class Map> auto populate(Scenario scenario, unsigned width) {
    auto map = std::make_unique<Map>();
    for (unsigned i = 0; i < scenario.population(width); ++i) {
        // An odd multiplier permutes the frame space. A sparse pressure run
        // empties every available arena, including holes far above low RAM.
        auto frame =
            scenario.work == Workload::pressure ? (base + i * 0x9e3779b9u) % frames : base + i;
        check(map->give(frame), "populate trial");
    }
    return map;
}

struct Sample {
    const char *name;
    usize bytes;
    std::array<u64, samples> ns{};

    void report(unsigned seed, unsigned width, Scenario scenario) const {
        auto sorted = ns;
        std::ranges::sort(sorted);
        auto median = sorted[samples / 2];
        auto calls = bytes ? scenario.calls(width) : 0;
        std::printf("%u,%u,%s,%s,%u,%zu,%u,%lu,%.3f", seed, width, scenario.name, name,
                    scenario.population(width), bytes, calls, median,
                    calls ? double(median) / calls : 0.);
        for (auto elapsed : ns)
            std::printf(",%lu", elapsed);
        std::printf("\n");
    }
};

void benchmark(unsigned seed) {
    auto pins = select_cpus();
    Random random(seed);
    std::printf("seed,threads,workload,candidate,free_frames,metadata_bytes,calls,median_ns,"
                "ns_per_call,r1_ns,r2_ns,r3_ns,r4_ns,r5_ns,r6_ns,r7_ns,r8_ns,r9_ns\n");
    for (unsigned width : {1u, 2u, 4u, 8u}) {
        if (width > pins.size())
            break;
        Team team(width, pins);
        for (auto scenario : scenarios) {
            auto locked = populate<Locked>(scenario, width);
            auto eager = populate<Eager>(scenario, width);
            auto lazy = populate<Lazy>(scenario, width);
            auto small = populate<Cache32>(scenario, width);
            auto large = populate<Cache64>(scenario, width);
            Control control;
            Sample results[]{
                {"barriers", 0},        {"ticket", sizeof(Locked)},   {"eager", sizeof(Eager)},
                {"lazy", sizeof(Lazy)}, {"cache32", sizeof(Cache32)}, {"cache64", sizeof(Cache64)}};
            std::array<unsigned, 6> order{0, 1, 2, 3, 4, 5};
            for (unsigned round = 0; round <= samples; ++round) {
                std::shuffle(order.begin(), order.end(), random);
                for (auto id : order) {
                    const auto elapsed = id == 0   ? team.run(control, scenario)
                                         : id == 1 ? team.run(*locked, scenario)
                                         : id == 2 ? team.run(*eager, scenario)
                                         : id == 3 ? team.run(*lazy, scenario)
                                         : id == 4 ? team.run(*small, scenario)
                                                   : team.run(*large, scenario);
                    if (round)
                        results[id].ns[round - 1] = elapsed;
                }
            }
            for (const auto &sample : results)
                sample.report(seed, width, scenario);
            std::fflush(stdout);
        }
    }
}
} // namespace

int main(int argc, char **argv) {
    if (argc == 1) {
        alarm(__has_feature(thread_sanitizer) ? 180 : 40);
        verify_all();
        std::puts("Frame map checks passed.");
        return 0;
    }
    unsigned seed = 42;
    bool valid = argc <= 3 && std::string_view(argv[1]) == "bench";
    if (argc == 3) {
        const std::string_view str(argv[2]);
        const auto result = std::from_chars(str.begin(), str.end(), seed);
        valid = valid && result.ec == std::errc{} && result.ptr == str.end();
    }
    if (!valid) {
        std::fprintf(stderr, "usage: %s [bench [seed]]\n", argv[0]);
        return 2;
    }
    benchmark(seed);
}
