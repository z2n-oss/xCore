#include "bench/array.hpp"
#include "bench/layout.hpp"
#include "bench/measure.hpp"
#include "bench/vm/page.hpp"
#include "client/console.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>
#include <utility>

namespace {
using namespace services;
constexpr u32 pairs = 16;
constexpr u64 watchdog_ms = 10000;

// The two tiny capacities fit in the object. The other paths cover a
// fixed 144-page direct array, a two-level radix tree and a sparse tree.
// Publish more keys than the sparse directory can hold before revisiting them.
struct Group {
    const char *name;
    u32 count;
    u64 pages;
};

constexpr Group groups[]{{"tiny", 3 * pairs, 0},
                         {"direct", 64, 144},
                         {"radix", 64, 2 * 512 * 512},
                         {"sparse", 208, 1ull << 33}};
constexpr u32 group_count = sizeof(groups) / sizeof(Group);
constexpr u32 offsets = [] {
    u32 total = 0;
    for (const auto &group : groups)
        total += group.count;
    return total;
}();
constexpr u32 mappings = 2 * offsets;

struct Objects {
    UniqueHandle small[2 * pairs];
    UniqueHandle large[group_count - 1];

    bool prepare() {
        auto create = [](UniqueHandle &out, u64 pages) {
            auto handle = create_memory(pages);
            if (!handle)
                return false;
            out = std::move(*handle);
            return true;
        };
        for (u32 i = 0; i < 2 * pairs; ++i)
            if (!create(small[i], i < pairs ? 1 : 2))
                return false;
        for (u32 i = 0; i < group_count - 1; ++i)
            if (!create(large[i], groups[i + 1].pages))
                return false;
        return true;
    }

    // Map one page even at the top of the sparse object. The strides
    // permute each object's offsets, including the final page on step 0.
    abi::MapRequest request(u32 group, u32 step) const {
        abi::MapRequest result{.length = page_size};
        if (!group) {
            const auto single = step < pairs;
            auto index = single ? step : pairs + (step - pairs) / 2;
            result.memory = small[index].get();
            result.offset = single ? 0 : (step - pairs) % 2 * page_size;
        } else {
            const auto pages = groups[group].pages;
            const auto stride = group == 1 ? 37ull : 0x9e3779b97f4a7c15ull;
            result.memory = large[group - 1].get();
            result.offset = (pages - 1 - step * stride % pages) * page_size;
        }
        return result;
    }
};

struct Team {
    static constexpr u32 sleeping = 1u << 30, stopped = 1u << 31;
    static constexpr u32 arrivals = sleeping - 1;

    // Each gate is used once. An old wake cannot advance the next round.
    struct Gate {
        u32 arrived{}, running{};
    };

    u32 cpus;
    u32 stride{benchmark::page_stride(cpus)};
    u32 failed{};
    u32 index{};
    char stage[32]{};
    Gate gates[2 * mappings + 2]{};

    // Each process records into its own cache-line-aligned slice. The
    // parent sorts the contiguous samples only after reaping the children.
    benchmark::Column<u64> map{};
    benchmark::Column<u64> unmap{};
    benchmark::Column<u64> fault[2]{};

    // Fork inherits the mapping but faults its own PTEs. Keep first
    // accesses to this control object outside the workload interval.
    void prefault(u32 id) {
        for (const auto &gate : gates)
            (void)__atomic_load_n(&gate.arrived, __ATOMIC_RELAXED);
        memset(map.data() + id * mappings, 0, mappings * sizeof(u64));
        memset(unmap.data() + id * mappings, 0, mappings * sizeof(u64));
        u32 base = 0;
        for (const auto &group : groups) {
            for (auto &pass : fault)
                memset(pass.data() + cpus * base + id * group.count, 0, group.count * sizeof(u64));
            base += group.count;
        }
    }

    bool aborted() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }

    bool fail(u32 id, const char *reason, u32 iteration = 0) {
        u32 none = 0;
        if (__atomic_compare_exchange_n(&failed, &none, id + 1, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            index = iteration;
            copy_string(stage, sizeof(stage), reason);
            for (auto &gate : gates)
                if (__atomic_fetch_or(&gate.arrived, stopped, __ATOMIC_RELEASE) & sleeping)
                    wake_word(gate.arrived, cpus);
        }
        return false;
    }

    bool meet(u32 number, u32 id, bool align = false) {
        auto &gate = gates[number];
        auto value = __atomic_add_fetch(&gate.arrived, 1, __ATOMIC_ACQ_REL);
        if ((value & arrivals) == cpus && (value & sleeping) && wake_word(gate.arrived, cpus) < 0)
            return fail(id, "wake", number);
        for (unsigned spins = 0; !(value & stopped) && (value & arrivals) != cpus; ++spins) {
            if (spins < 1024)
                asm volatile("pause" ::: "memory");
            else if (!(value & sleeping))
                __atomic_fetch_or(&gate.arrived, sleeping, __ATOMIC_ACQ_REL);
            else {
                auto status = wait_word(gate.arrived, value, watchdog_ms);
                if (status != Status::ok && status != Status::conflict)
                    return fail(id, "barrier", number);
            }
            value = __atomic_load_n(&gate.arrived, __ATOMIC_ACQUIRE);
        }
        if (value & stopped)
            return false;
        // A sleeping vCPU may still be returning from the waiter. Give it
        // a short window to join the fault race without timing the wake.
        if (align && (value & sleeping)) {
            __atomic_fetch_add(&gate.running, 1, __ATOMIC_ACQ_REL);
            for (unsigned i = 0; i < 4096; ++i) {
                if (__atomic_load_n(&gate.running, __ATOMIC_ACQUIRE) == cpus)
                    break;
                asm volatile("pause" ::: "memory");
            }
        }
        return true;
    }
};

u64 tag(u32 step, u32 id) {
    return 0xcafe000000000000ull | (u64(step) << 16) | id;
}

struct Lane {
    Team &team;
    u32 id;

    bool visit(abi::MapRequest request, u32 iteration, u64 &latency) const {
        const auto stride = team.stride;
        constexpr u32 words = page_size / sizeof(u64);
        const auto mine = id * stride;
        const auto start = benchmark::timestamp();
        auto view = Mapping::create(request);
        const auto mapped = benchmark::timestamp();
        if (!view || mapped <= start)
            return team.fail(id, "map", iteration);
        const auto slot = id * mappings + iteration;
        team.map[slot] = mapped - start;
        auto *page = view->data<volatile u64>();
        if (!team.meet(1 + 2 * iteration, id, true))
            return false;

        // Only the first load is timed. Both passes fault a new PTE. In
        // the second pass the object must retain the first pass's frame.
        const auto before = benchmark::timestamp();
        const auto prior = page[mine];
        const auto after = benchmark::timestamp();
        if (after <= before)
            return team.fail(id, "timestamp", iteration);
        latency = after - before;
        if (iteration < offsets) {
            // Check the entire page exactly once across all processes.
            // Each slice belongs to one writer throughout the initial check.
            for (auto base = mine; base < words; base += team.cpus * stride)
                for (u32 j = 0; j < stride; ++j)
                    if (page[base + j])
                        return team.fail(id, "zero", iteration);
            if (prior)
                return team.fail(id, "first load", iteration);
        } else if (prior != tag(iteration - offsets, id) || page[mine + stride - 1] != ~prior) {
            return team.fail(id, "residency", iteration);
        }

        page[mine] = tag(iteration, id);
        page[mine + stride - 1] = ~tag(iteration, id);
        if (!team.meet(2 + 2 * iteration, id))
            return false;
        for (u32 peer = 0; peer < team.cpus; ++peer) {
            const auto base = peer * stride;
            if (page[base] != tag(iteration, peer) ||
                page[base + stride - 1] != ~tag(iteration, peer))
                return team.fail(id, "publication", iteration);
        }

        const auto done = benchmark::timestamp();
        const auto status = view->unmap();
        const auto end = benchmark::timestamp();
        if (status != Status::ok || end <= done)
            return team.fail(id, "unmap", iteration);
        team.unmap[slot] = end - done;
        return true;
    }

    bool run(const Objects &objects, u64 &elapsed) const {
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
        team.prefault(id);
        if (!team.meet(0, id))
            return false;
        const auto start = benchmark::timestamp();
        for (u32 pass = 0; pass < 2; ++pass) {
            u32 base = 0;
            for (u32 group = 0; group < group_count; ++group) {
                const auto count = groups[group].count;
                auto *ticks = team.fault[pass].data() + team.cpus * base + id * count;
                for (u32 i = 0; i < count; ++i)
                    if (!visit(objects.request(group, i), pass * offsets + base + i, ticks[i]))
                        return false;
                base += count;
            }
        }
        if (!team.meet(1 + 2 * mappings, id))
            return false;
        const auto end = benchmark::timestamp();
        if (end <= start || cpu() != id || affinity() != mask)
            return team.fail(id, "migration");
        elapsed = end - start;
        return true;
    }
};

bool report(Team &team, u64 elapsed) {
    Text<1536> out;
    out.append("ALIASES PASS cpus=")
        .decimal(team.cpus)
        .append(" offsets=")
        .decimal(offsets)
        .append(" maps=")
        .decimal(mappings * team.cpus)
        .append(" elapsed_tsc=")
        .decimal(elapsed);
    auto series = [&](const char *name, const char *pass, u64 *data, u32 count) {
        const auto p = benchmark::percentiles(data, count);
        auto field = [&](const char *suffix, u64 value) {
            out.append(' ').append(name).append(pass).append(suffix).decimal(value);
        };
        field("_p50=", p.p50);
        field("_p95=", p.p95);
        field("_p99=", p.p99);
    };
    series("map", "", team.map.data(), team.cpus * mappings);
    series("unmap", "", team.unmap.data(), team.cpus * mappings);
    u32 base = 0;
    for (const auto &group : groups) {
        for (u32 pass = 0; pass < 2; ++pass)
            series(group.name, pass ? "_hot" : "_first", team.fault[pass].data() + team.cpus * base,
                   team.cpus * group.count);
        base += group.count;
    }
    out.append('\n');
    return !out.truncated() && print_bytes(out.c_str(), out.size()) == Status::ok;
}
} // namespace

int app_main(const abi::Startup &) {
    const auto cpus = cpu_count();
    Objects objects;
    benchmark::Layout layout{sizeof(Team)};
    const auto map = layout.reserve<u64>(cpus * mappings);
    const auto unmap = layout.reserve<u64>(cpus * mappings);
    const auto first = layout.reserve<u64>(cpus * offsets);
    const auto hot = layout.reserve<u64>(cpus * offsets);
    auto object = create_memory(layout.pages());
    if (!cpus || cpus > abi::max_cpus || !benchmark::page_stride(cpus) || !object ||
        !objects.prepare()) {
        line("ALIASES FAIL stage=objects");
        return 1;
    }
    auto shared = Mapping::map(object->get(), true);
    if (!shared) {
        line("ALIASES FAIL stage=share");
        return 1;
    }
    object->reset();
    auto &team = *::new (shared->data()) Team{cpus};
    map.bind(&team, team.map);
    unmap.bind(&team, team.unmap);
    first.bind(&team, team.fault[0]);
    hot.bind(&team, team.fault[1]);
    u64 elapsed{};
    {
        benchmark::Array<u64> children(cpus);
        if (!children) {
            line("ALIASES FAIL stage=children");
            return 1;
        }
        ScopeExit reap{[&] {
            for (u32 id = 1; id < cpus && children[id]; ++id) {
                const auto child = wait_process(children[id]);
                if (!child || child->vector != -1 || child->code)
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
                return Lane{team, id}.run(objects, elapsed) ? 0 : 1;
            }
            children[id] = *pid;
        }
        if (!team.aborted())
            Lane{team, 0}.run(objects, elapsed);
    }
    if (team.aborted() || !elapsed) {
        Text<128> error;
        line(error.append("ALIASES FAIL stage=")
                 .append(team.stage)
                 .append(" cpu=")
                 .decimal(team.failed ? team.failed - 1 : 0)
                 .append(" index=")
                 .decimal(team.index)
                 .c_str());
        return 1;
    }
    return report(team, elapsed) ? 0 : 1;
}
