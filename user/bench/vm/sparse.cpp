#include "bench/array.hpp"
#include "bench/layout.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;
constexpr u32 rounds = 256;
constexpr u64 pages = 1ull << 33;
constexpr u64 watchdog_ms = 10000;

enum Pass : u32 { first, remap, hot, passes };

constexpr u32 mappings = rounds * passes;

// Shuffle a whole lane before starting the clocks. The second permutation
// belongs to a different process and covers the same keys exactly once.
struct Order {
    u32 index[rounds]{};

    explicit Order(u32 seed) {
        for (u32 i = 0; i < rounds; ++i) {
            seed = seed * 1664525u + 1013904223u;
            const auto j = u64(seed) * (i + 1) >> 32;
            index[i] = index[j];
            index[j] = i;
        }
    }
};

// Multiplication by an odd number permutes the page numbers of this
// power-of-two object. Key zero deliberately exercises its final page.
constexpr u64 offset(u32 key, bool stride) {
    // On the second workload every key shares its low nine bits.
    return (pages - 1 - (key * (stride ? 512ull : 0xd1b54a32d192ed03ull) % pages)) * page_size;
}

constexpr u32 hot_key(u32 id) {
    return id * rounds + id;
}

template <u32 N> struct Series {
    benchmark::Column<u64> ticks{};

    void prepare(u32 id) { memset(ticks.data() + id * N, 0, N * sizeof(u64)); }

    u64 &at(u32 id, u32 i) { return ticks[id * N + i]; }

    void report(Text<1024> &out, const char *name, u32 cpus) {
        const auto p = benchmark::percentiles(ticks.data(), cpus * N);
        out.append(' ').append(name).append("_p50=").decimal(p.p50);
        out.append(' ').append(name).append("_p95=").decimal(p.p95);
        out.append(' ').append(name).append("_p99=").decimal(p.p99);
    }
};

struct Team {
    static constexpr u32 cancelled = 1u << 31;
    u32 cpus;
    bool stride;
    u32 arrived{}, phase{}, failed{}, iteration{};
    char stage[32]{};
    benchmark::Column<u64> pid{};
    Series<rounds> fault[passes]{};
    Series<mappings> hit{}, map{}, unmap{};

    bool aborted() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }

    bool fail(u32 id, const char *reason, u32 step = 0) {
        u32 none = 0;
        if (__atomic_compare_exchange_n(&failed, &none, id + 1, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            iteration = step;
            copy_string(stage, sizeof(stage), reason);
            const auto stop = [&](u32 &word) {
                __atomic_fetch_or(&word, cancelled, __ATOMIC_RELEASE);
                wake_word(word, cpus);
            };
            stop(arrived);
            stop(phase);
        }
        return false;
    }

    bool wait(u32 id, u32 &word, u32 target) {
        for (;;) {
            const auto seen = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
            if (seen & cancelled)
                return false;
            if (seen >= target)
                return true;
            const auto status = wait_word(word, seen, watchdog_ms);
            if (status != Status::ok && status != Status::conflict)
                return fail(id, "barrier", target);
        }
    }

    // Synchronize only the pass boundaries. Within a pass every CPU can
    // fault unrelated keys at its own pace. CPU 0 times both endpoints.
    bool meet(u32 id, u32 step, u64 &elapsed) {
        const auto target = step * (cpus - 1);
        if (id) {
            if (__atomic_add_fetch(&arrived, 1, __ATOMIC_ACQ_REL) == target &&
                wake_word(arrived) < 0)
                return fail(id, "arrival", step);
            return wait(id, phase, step);
        }
        if (!wait(id, arrived, target))
            return false;
        if (step == 1)
            elapsed = benchmark::timestamp();
        if (step == passes + 1) {
            const auto end = benchmark::timestamp();
            if (end <= elapsed)
                return fail(id, "elapsed");
            elapsed = end - elapsed;
        }
        __atomic_fetch_add(&phase, 1, __ATOMIC_RELEASE);
        return wake_word(phase, cpus) >= 0 || fail(id, "release", step);
    }

    u64 tag(u32 id, u32 key) const { return (u64(pid[id]) << 32) | key; }
};

struct Lane {
    Team &team;
    u32 id;
    Handle object;

    bool check(volatile u64 *page, u64 prior, u32 pass, u32 key, u32 step) const {
        constexpr u32 words = page_size / sizeof(u64);
        constexpr u32 stride = 64 / sizeof(u64);
        const auto owner = key / rounds;
        const auto stamp = team.tag(owner, key);
        if (pass == first) {
            if (prior)
                return team.fail(id, "initial", key);
            for (u32 i = 0; i < words; ++i)
                if (page[i])
                    return team.fail(id, "zero", key);
            page[0] = stamp;
            for (u32 i = 1; i < words; i += stride)
                page[i] = stamp ^ i;
            page[words - 1] = ~stamp;
            return true;
        }
        if (prior != stamp || page[words - 1] != ~stamp)
            return team.fail(id, "identity", key);
        if (pass == remap) {
            for (u32 i = 1; i < words; i += stride)
                if (page[i] != (stamp ^ i))
                    return team.fail(id, "contents", key);
            if (page[2] || page[3])
                return team.fail(id, "alias", key);
            // Return a receipt to the original owner through its hot key.
            if (key == hot_key(owner))
                page[2] = team.tag(id, key);
        } else {
            const auto peer = (id + team.cpus - 1) % team.cpus;
            if (page[2] != team.tag(peer, key) || page[3] != step)
                return team.fail(id, "receipt", step);
            page[3] = step + 1;
        }
        return true;
    }

    bool visit(u32 pass, u32 step, u32 key) const {
        const auto i = pass * rounds + step;
        const abi::MapRequest request{
            .length = page_size, .offset = offset(key, team.stride), .memory = object};
        const auto start = benchmark::timestamp();
        auto view = Mapping::create(request);
        const auto mapped = benchmark::timestamp();
        if (!view)
            return team.fail(id, "map", i);
        auto *page = view->data<volatile u64>();
        // Every first load needs a new PTE. The immediate repeat gives
        // the cost of reading through an already installed translation.
        const auto before = benchmark::timestamp();
        const auto prior = page[0];
        const auto loaded = benchmark::timestamp();
        const auto repeat = page[0];
        const auto ready = benchmark::timestamp();
        if (repeat != prior)
            return team.fail(id, "unstable", i);
        if (!check(page, prior, pass, key, step))
            return false;
        const auto done = benchmark::timestamp();
        const auto status = view->unmap();
        const auto end = benchmark::timestamp();
        if (status != Status::ok)
            return team.fail(id, "unmap", i);
        if (mapped <= start || loaded <= before || ready <= loaded || end <= done)
            return team.fail(id, "timestamp", i);
        team.fault[pass].at(id, step) = loaded - before;
        team.hit.at(id, i) = ready - loaded;
        team.map.at(id, i) = mapped - start;
        team.unmap.at(id, i) = end - done;
        return true;
    }

    bool run(u64 &elapsed) const {
        const auto original = affinity();
        const auto mask = 1ull << id;
        if (!original || set_affinity(mask) != Status::ok)
            return team.fail(id, "pin");
        ScopeExit restore{[&] {
            if (set_affinity(original) != Status::ok)
                team.fail(id, "restore");
        }};
        if (cpu() != id || affinity() != mask)
            return team.fail(id, "affinity");
        team.pid[id] = environment().pid;
        const Order publish{2 * id + 1}, revisit{2 * id + 2};
        for (auto &series : team.fault)
            series.prepare(id);
        team.hit.prepare(id);
        team.map.prepare(id);
        team.unmap.prepare(id);
        if (!team.meet(id, 1, elapsed))
            return false;
        const auto peer = (id + 1) % team.cpus;
        for (u32 pass = 0; pass < passes; ++pass) {
            for (u32 i = 0; i < rounds; ++i) {
                const auto key = pass == first   ? id * rounds + publish.index[i]
                                 : pass == remap ? peer * rounds + revisit.index[i]
                                                 : hot_key(id);
                if (!visit(pass, i, key))
                    return false;
            }
            if (cpu() != id || affinity() != mask)
                return team.fail(id, "migration", pass);
            if (!team.meet(id, pass + 2, elapsed))
                return false;
        }
        return true;
    }
};

bool report(Team &team, u64 elapsed) {
    Text<1024> out;
    out.append(team.stride ? "STRIDE PASS cpus=" : "SPARSE PASS cpus=")
        .decimal(team.cpus)
        .append(" keys=")
        .decimal(rounds * team.cpus)
        .append(" maps=")
        .decimal(mappings * team.cpus)
        .append(" elapsed_tsc=")
        .decimal(elapsed);
    team.fault[first].report(out, "first", team.cpus);
    team.fault[remap].report(out, "remap", team.cpus);
    team.fault[hot].report(out, "hot", team.cpus);
    team.hit.report(out, "hit", team.cpus);
    team.map.report(out, "map", team.cpus);
    team.unmap.report(out, "unmap", team.cpus);
    out.append('\n');
    return !out.truncated() && print_bytes(out.c_str(), out.size()) == Status::ok;
}
} // namespace

int app_main(const abi::Startup &startup) {
    const bool stride = equal(startup.args, "stride");
    if (startup.args[0] && !stride) {
        line("usage: sparse [stride]");
        return 1;
    }
    const auto cpus = cpu_count();
    if (cpus < 2 || cpus > abi::max_cpus || cpus > rounds || cpus * rounds * 512ull > pages) {
        line("SPARSE FAIL stage=cpus");
        return 1;
    }
    benchmark::Layout layout{sizeof(Team)};
    const auto pids = layout.reserve<u64>(cpus);
    const auto faults = layout.reserve<u64>(cpus * rounds);
    const auto remaps = layout.reserve<u64>(cpus * rounds);
    const auto hots = layout.reserve<u64>(cpus * rounds);
    const auto hits = layout.reserve<u64>(cpus * mappings);
    const auto maps = layout.reserve<u64>(cpus * mappings);
    const auto unmaps = layout.reserve<u64>(cpus * mappings);
    auto object = create_memory(pages);
    auto control = create_memory(layout.pages());
    if (!object || !control) {
        line("SPARSE FAIL stage=setup");
        return 1;
    }
    auto shared = Mapping::map(control->get(), true);
    if (!shared) {
        line("SPARSE FAIL stage=share");
        return 1;
    }
    control->reset();
    auto &team = *::new (shared->data()) Team{cpus, stride};
    pids.bind(&team, team.pid);
    faults.bind(&team, team.fault[first].ticks);
    remaps.bind(&team, team.fault[remap].ticks);
    hots.bind(&team, team.fault[hot].ticks);
    hits.bind(&team, team.hit.ticks);
    maps.bind(&team, team.map.ticks);
    unmaps.bind(&team, team.unmap.ticks);
    u64 elapsed{};
    {
        benchmark::Array<u64> children(cpus);
        if (!children) {
            line("SPARSE FAIL stage=children");
            return 1;
        }
        ScopeExit reap{[&] {
            for (u32 id = 1; id < cpus && children[id]; ++id) {
                const auto child = wait_process(children[id]);
                if (!child || child->vector != -1 || child->code || team.pid[id] != children[id])
                    team.fail(id, "child");
            }
        }};
        for (u32 id = 1; id < cpus && !team.aborted(); ++id) {
            auto pid = fork_process();
            if (!pid) {
                team.fail(id, "fork");
                break;
            }
            if (!*pid) {
                reap.release();
                return Lane{team, id, object->get()}.run(elapsed) ? 0 : 1;
            }
            children[id] = *pid;
        }
        if (!team.aborted())
            Lane{team, 0, object->get()}.run(elapsed);
    }
    if (team.aborted() || !elapsed) {
        Text<128> error;
        line(error.append("SPARSE FAIL stage=")
                 .append(team.stage)
                 .append(" cpu=")
                 .decimal(team.failed ? team.failed - 1 : 0)
                 .append(" index=")
                 .decimal(team.iteration)
                 .c_str());
        return 1;
    }
    return report(team, elapsed) ? 0 : 1;
}
