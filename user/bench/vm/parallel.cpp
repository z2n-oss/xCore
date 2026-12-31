#include "bench/array.hpp"
#include "bench/layout.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include "protocol/echo.hpp"
#include <xc/objects.hpp>
#include <xc/ownership.hpp>
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;
constexpr u32 rounds = 16;
constexpr u32 pages = 256;
constexpr u64 watchdog_ms = 10000;

// Every stage gets its own arrival count. Fast peers can enter the next
// stage without resetting a word that another process may still be reading.
template <u32 stages> struct TeamState {
    static constexpr u32 sleeping = 1u << 30, stopped = 1u << 31;
    static constexpr u32 arrivals = sleeping - 1;

    struct alignas(64) Gate {
        u32 word;
        u32 running;
        u32 ready;
    };

    Gate gates[stages + 2];
    u32 failed;
    u32 lane;
    char stage[32];

    static auto columns(benchmark::Layout &, u32) {
        return [](TeamState &) {};
    }

    bool aborted() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }

    bool fail(u32 id, const char *reason) {
        if (!__atomic_exchange_n(&failed, 1, __ATOMIC_ACQ_REL)) {
            // Only the first failed process reports its cause. The parent
            // reads the diagnostic after waiting for every launched child.
            lane = id;
            copy_string(stage, sizeof(stage), reason);
            for (auto &gate : gates) {
                if (__atomic_fetch_or(&gate.word, stopped, __ATOMIC_RELEASE) & sleeping)
                    wake_word(gate.word, ~usize{});
            }
        }
        return false;
    }

    bool arrive(u32 index, u32 id, u32 cpus) {
        auto &word = gates[index].word;
        auto value = __atomic_add_fetch(&word, 1, __ATOMIC_ACQ_REL);
        if ((value & arrivals) == cpus && (value & sleeping) && wake_word(word, cpus) < 0)
            return fail(id, "wake");
        // Avoid a kernel round trip for nearby arrivals. Once a sleeper
        // advertises itself, either the last arrival wakes it or wait_word
        // observes the intervening change. The timeout catches a lost peer.
        for (unsigned spins = 0; !(value & stopped) && (value & arrivals) != cpus; ++spins) {
            if (spins < 512) {
                asm volatile("pause" ::: "memory");
            } else if (!(value & sleeping)) {
                __atomic_fetch_or(&word, sleeping, __ATOMIC_ACQ_REL);
            } else {
                const auto status = wait_word(word, value, watchdog_ms);
                if (status != Status::ok && status != Status::conflict)
                    return fail(id, "barrier");
            }
            value = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
        }
        if (value & stopped)
            return false;
        if (!index || index > stages)
            return true;
        // A wake only makes a peer runnable. First wait for every worker
        // to resume in user mode, then have each acknowledge that it saw
        // the whole team before anyone issues the measured syscall.
        const auto deadline = clock_ms() + watchdog_ms;
        auto meet = [&](u32 &count, const char *stage) {
            auto seen = __atomic_add_fetch(&count, 1, __ATOMIC_ACQ_REL);
            // Keep the launch poll in guest user mode. In particular, a
            // long PAUSE loop can cause a VM exit just before the walk.
            for (unsigned spins = 0; seen != cpus; ++spins) {
                if ((spins & 8191) == 8191) {
                    if (aborted())
                        return false;
                    if (clock_ms() >= deadline)
                        return fail(id, stage);
                }
                seen = __atomic_load_n(&count, __ATOMIC_ACQUIRE);
            }
            return !aborted();
        };
        return meet(gates[index].running, "resume") && meet(gates[index].ready, "launch");
    }
};

using Team = TeamState<rounds>;
static_assert(sizeof(Team) <= page_size);

u64 tag(u32 id, u32 generation, u32 page) {
    return 0xc0de000000000000ull | (u64(id) << 32) | (u64(generation) << 16) | page;
}

bool worker(Team &team, u32 id, u32 cpus, u64 &elapsed) {
    const auto original = affinity();
    const auto mask = 1ull << id;
    if (!original || original >> abi::max_cpus || set_affinity(mask) != Status::ok)
        return team.fail(id, "pin");
    ScopeExit restore{[&] { (void)set_affinity(original); }};
    if (cpu() != id || affinity() != mask)
        return team.fail(id, "migration");
    auto memory = Mapping::allocate(pages);
    if (!memory)
        return team.fail(id, "allocate");
    constexpr usize stride = page_size / sizeof(u64);
    auto *base = memory->data<volatile u64>();
    for (u32 i = 0; i < pages; ++i) {
        base[i * stride] = tag(id, 0, i);
        base[(i + 1) * stride - 1] = ~tag(id, 0, i);
    }
    EventLoop loop;
    u32 generation = 0;
    if (!team.arrive(0, id, cpus))
        return false;
    const auto start = benchmark::timestamp();
    for (u32 round = 1; round <= rounds; ++round) {
        if (!team.arrive(round, id, cpus))
            return false;
        auto copy = memory->snapshot();
        if (!copy)
            return team.fail(id, "snapshot");
        auto ping = message(EchoOp::ping);
        const auto cookie = tag(id, round, 0);
        ping.args[0] = cookie;
        ping.args[1] = environment().pid;
        if (!loop.post(service(Slot::echo), cookie, ping) || loop.flush() != Status::ok)
            return team.fail(id, "submit");

        // Overlap the outstanding echo with writes to alternating views.
        // Each first word must diverge, while the last word survives COW.
        auto *snapshot = copy->data<volatile u64>();
        auto *writer = round % 2 ? snapshot : base;
        auto *other = round % 2 ? base : snapshot;
        for (u32 i = 0; i < pages; ++i)
            writer[i * stride] = tag(id, round, i);
        for (u32 i = 0; i < pages; ++i) {
            const auto last = (i + 1) * stride - 1;
            if (writer[i * stride] != tag(id, round, i) ||
                other[i * stride] != tag(id, generation, i) || writer[last] != ~tag(id, 0, i) ||
                other[last] != ~tag(id, 0, i))
                return team.fail(id, "isolation");
        }
        if (writer == base)
            generation = round;
        Event event{};
        if (loop.wait(event, watchdog_ms) != Status::ok || event.kind != Kind::response ||
            event.status != Status::ok || event.cookie != cookie || event.message.op != ping.op ||
            event.message.args[0] != cookie || event.message.args[1] != ping.args[1])
            return team.fail(id, "echo");
        if (cpu() != id)
            return team.fail(id, "affinity");
    }
    if (!team.arrive(rounds + 1, id, cpus))
        return false;
    const auto end = benchmark::timestamp();
    if (end <= start)
        return team.fail(id, "tsc");
    elapsed = end - start;
    return true;
}

void report(const abi::Statistics &stats, u64 elapsed) {
    const auto completed = rounds * stats.cpus;
    Text<240> output;
    output.append("PARALLEL PASS cpus=")
        .decimal(stats.cpus)
        .append(" rounds=")
        .decimal(rounds)
        .append(" pages=")
        .decimal(pages)
        .append(" snapshots=")
        .decimal(completed)
        .append(" writes=")
        .decimal(completed * pages)
        .append(" echoes=")
        .decimal(completed)
        .append(" elapsed_tsc=")
        .decimal(elapsed)
        .append(" kernel_parallel_peak=")
        .decimal(stats.kernel_parallel_peak);
    line(output.c_str());
}

// Exercise a short retirement, a drained root, frames interleaved across
// two owners and the final mapping of a shared object. Every worker has
// its own address space. Only the unmap call contributes to the quantiles.
enum Pass : u32 { small, dense, mixed, shared_object, passes };

constexpr unsigned repetitions = 64;

struct Returns : TeamState<passes * repetitions> {
    benchmark::Column<u64> samples{};

    static auto columns(benchmark::Layout &layout, u32 cpus) {
        const auto data = layout.reserve<u64>(passes * cpus * repetitions);
        return [data](Returns &team) { data.bind(&team, team.samples); };
    }

    u64 *ticks(u32 pass, u32 cpus) { return samples.data() + pass * cpus * repetitions; }
};

Result<Mapping> reserve(u32 pass, u32 count) {
    if (pass != shared_object)
        return Mapping::allocate(count);
    auto handle = create_memory(count);
    if (!handle)
        return std::unexpected(handle.error());
    // The mapping becomes the last owner when this handle leaves scope.
    return Mapping::map(handle->get(), true);
}

bool reclaim(Returns &team, u32 id, u32 cpus, u64 &elapsed) {
    const auto original = affinity();
    if (!original || set_affinity(1ull << id) != Status::ok)
        return team.fail(id, "pin");
    ScopeExit restore{[&] {
        if (set_affinity(original) != Status::ok)
            team.fail(id, "restore");
    }};
    u32 current = id;
    constexpr auto stride = page_size / sizeof(u64);
    for (u32 pass = 0; pass < passes; ++pass)
        for (u32 i = 0; i < repetitions; ++i)
            team.ticks(pass, cpus)[id * repetitions + i] = 0;
    if (!team.arrive(0, id, cpus))
        return false;
    const auto start = benchmark::timestamp();
    for (u32 pass = 0; pass < passes; ++pass) {
        const u32 count = pass == small ? 64 : pages;
        for (u32 round = 0; round < repetitions; ++round) {
            const auto step = pass * repetitions + round + 1;
            auto area = reserve(pass, count);
            if (!area)
                return team.fail(id, "reserve");
            auto *base = area->data<volatile u64>();
            for (u32 parity = 0; parity < 2; ++parity) {
                if (pass == mixed && parity) {
                    current = (current + 1) % cpus;
                    if (set_affinity(1ull << current) != Status::ok)
                        return team.fail(id, "move");
                }
                if (cpu() != current)
                    return team.fail(id, "placement");
                for (u32 i = parity; i < count; i += 2) {
                    const auto tail = (i + 1) * stride - 1;
                    if (base[i * stride] || base[tail])
                        return team.fail(id, "reuse");
                    base[i * stride] = tag(id, step, i);
                    base[tail] = ~tag(id, step, i);
                }
            }
            for (u32 i = 0; i < count; ++i)
                if (base[i * stride] != tag(id, step, i) ||
                    base[(i + 1) * stride - 1] != ~tag(id, step, i))
                    return team.fail(id, "alias");
            if (!team.arrive(step, id, cpus))
                return false;
            const auto before = benchmark::timestamp();
            const auto status = area->unmap();
            const auto end = benchmark::timestamp();
            if (status != Status::ok || end <= before)
                return team.fail(id, "drop");
            team.ticks(pass, cpus)[id * repetitions + round] = end - before;
        }
    }
    if (!team.arrive(passes * repetitions + 1, id, cpus))
        return false;
    const auto end = benchmark::timestamp();
    elapsed = end - start;
    return end > start || team.fail(id, "clock");
}

void report_returns(Returns &team, u32 cpus, u64 elapsed) {
    constexpr const char *names[]{"short", "dense", "mixed", "shared"};
    Text<640> text;
    text.append("RECLAIM PASS cpus=")
        .decimal(cpus)
        .append(" maps=")
        .decimal(passes * repetitions * cpus)
        .append(" elapsed_tsc=")
        .decimal(elapsed);
    for (u32 i = 0; i < passes; ++i) {
        const auto sample = benchmark::percentiles(team.ticks(i, cpus), cpus * repetitions);
        const auto field = [&](const char *suffix, u64 ticks) {
            text.append(" ").append(names[i]).append(suffix).decimal(ticks);
        };
        field("_p50=", sample.p50);
        field("_p95=", sample.p95);
        field("_p99=", sample.p99);
    }
    text.append(" verified_pages=").decimal((64 + 3 * pages) * repetitions * cpus);
    if (text.truncated() || print_bytes(text.c_str(), text.size(), true) != Status::ok)
        (void)team.fail(0, "report");
}

constexpr unsigned operations = 2048;

// The handles name empty regions. Each CPU owns a disjoint sample slice.
struct Handles : TeamState<1> {
    benchmark::Column<u64> open{}, close{};

    static auto columns(benchmark::Layout &layout, u32 cpus) {
        const auto created = layout.reserve<u64>(cpus * operations);
        const auto closed = layout.reserve<u64>(cpus * operations);
        return [created, closed](Handles &team) {
            created.bind(&team, team.open);
            closed.bind(&team, team.close);
        };
    }
};

template <unsigned width> bool handles(Handles &team, u32 id, u32 cpus, u64 &elapsed) {
    static_assert(operations % width == 0);
    const auto original = affinity();
    if (!original || set_affinity(1ull << id) != Status::ok)
        return team.fail(id, "pin");
    ScopeExit restore{[&] {
        if (set_affinity(original) != Status::ok)
            team.fail(id, "restore");
    }};
    const auto base = id * operations;
    memset(team.open.data() + base, 0, operations * sizeof(u64));
    memset(team.close.data() + base, 0, operations * sizeof(u64));
    UniqueHandle live[width];
    Handle stale{};
    if (!team.arrive(1, id, cpus))
        return false;
    const auto start = benchmark::timestamp();
    for (unsigned round = 0; round < operations / width; ++round) {
        const auto offset = base + round * width;
        for (unsigned i = 0; i < width; ++i) {
            const auto before = benchmark::timestamp();
            auto region = create_memory(1 + i % 3);
            const auto end = benchmark::timestamp();
            if (!region || before >= end)
                return team.fail(id, "create");
            live[i] = static_cast<UniqueHandle &&>(*region);
            team.open[offset + i] = end - before;
        }
        auto info = inspect(live[0].get());
        if (!info || info->resource.kind != Object::region || info->rights != Rights::memory_all ||
            (stale && inspect(stale) != std::unexpected(Status::denied)))
            return team.fail(id, "generation");
        stale = live[0].get();
        for (unsigned i = 0; i < width; ++i) {
            const auto before = benchmark::timestamp();
            live[i * 5 % width].reset();
            const auto end = benchmark::timestamp();
            if (before >= end)
                return team.fail(id, "close");
            team.close[offset + i] = end - before;
        }
        if (cpu() != id || inspect(stale) != std::unexpected(Status::denied))
            return team.fail(id, "stale");
    }
    if (!team.arrive(2, id, cpus))
        return false;
    const auto finish = benchmark::timestamp();
    elapsed = finish - start;
    return finish > start || team.fail(id, "clock");
}

void report_handles(Handles &team, u32 cpus, u64 elapsed, bool siblings) {
    const auto count = cpus * operations;
    const auto open = benchmark::percentiles(team.open.data(), count);
    const auto close = benchmark::percentiles(team.close.data(), count);
    Text<320> out;
    out.append(siblings ? "SIBLINGS PASS cpus=" : "HANDLES PASS cpus=")
        .decimal(cpus)
        .append(" cycles=")
        .decimal(count)
        .append(" elapsed_tsc=")
        .decimal(elapsed)
        .append(" create_p50=")
        .decimal(open.p50)
        .append(" create_p95=")
        .decimal(open.p95)
        .append(" create_p99=")
        .decimal(open.p99)
        .append(" close_p50=")
        .decimal(close.p50)
        .append(" close_p95=")
        .decimal(close.p95)
        .append(" close_p99=")
        .decimal(close.p99);
    if (out.truncated() || print_bytes(out.c_str(), out.size(), true) != Status::ok)
        team.fail(0, "report");
}

int siblings() {
    const auto cpus = cpu_count();
    benchmark::Layout layout{sizeof(Handles)};
    const auto bind = Handles::columns(layout, cpus);
    auto storage = Mapping::allocate(layout.pages());
    if (!storage || cpus < 2 || cpus > abi::max_cpus) {
        line("SIBLINGS FAIL stage=setup");
        return 1;
    }
    auto &team = *::new (storage->data()) Handles{};
    bind(team);

    struct Lane {
        Handles *team;
        u32 id, cpus;
    };

    benchmark::Array<Lane> lanes(cpus);
    benchmark::Array<Thread> workers(cpus);
    if (!workers || !lanes) {
        line("SIBLINGS FAIL stage=workers");
        return 1;
    }

    auto work = [](void *arg) -> i32 {
        const auto &lane = *static_cast<Lane *>(arg);
        u64 elapsed{};
        return handles<4>(*lane.team, lane.id, lane.cpus, elapsed) ? 0 : 1;
    };
    u32 next = 1;
    for (; next < cpus; ++next) {
        lanes[next] = {&team, next, cpus};
        if (workers[next].start(work, &lanes[next], 1ull << next) != Status::ok) {
            team.fail(next, "thread");
            break;
        }
    }
    u64 elapsed{};
    if (!team.aborted())
        (void)handles<4>(team, 0, cpus, elapsed);
    for (u32 i = 1; i < next; ++i)
        if (workers[i].join() != 0)
            team.fail(i, "join");
    if (team.aborted()) {
        Text<96> error;
        line(error.append("SIBLINGS FAIL cpu=")
                 .decimal(team.lane)
                 .append(" stage=")
                 .append(team.stage)
                 .c_str());
        return 1;
    }
    report_handles(team, cpus, elapsed, true);
    return team.aborted() ? 1 : 0;
}

template <class Group, class Work, class Report> int run(Work work, Report summary) {
    const auto cpus = cpu_count();
    benchmark::Layout layout{sizeof(Group)};
    const auto bind = Group::columns(layout, cpus);
    auto object = create_memory(layout.pages());
    if (cpus < 2 || cpus > abi::max_cpus || !object) {
        line("PARALLEL FAIL stage=setup");
        return 1;
    }
    auto shared = Mapping::map(object->get(), true);
    if (!shared) {
        line("PARALLEL FAIL stage=share");
        return 1;
    }
    object->reset();
    auto &team = *::new (shared->data()) Group{};
    bind(team);
    u64 elapsed{};
    {
        benchmark::Array<u64> children(cpus);
        if (!children) {
            line("PARALLEL FAIL stage=children");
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
                reap.release(); // The parent owns every wait, including older siblings.
                return work(team, id, cpus, elapsed) ? 0 : 1;
            }
            children[id] = *pid;
        }
        const auto mask = affinity();
        if (!team.aborted() && work(team, 0, cpus, elapsed) && affinity() != mask)
            team.fail(0, "restore");
    }
    if (team.aborted()) {
        Text<96> error;
        line(error.append("PARALLEL FAIL cpu=")
                 .decimal(team.lane)
                 .append(" stage=")
                 .append(team.stage)
                 .c_str());
        return 1;
    }
    summary(team, cpus, elapsed);
    return team.aborted() ? 1 : 0;
}
} // namespace

int app_main(const abi::Startup &startup) {
    if (equal(startup.args, "handles"))
        return run<Handles>(handles<abi::depth>, [](Handles &team, u32 cpus, u64 elapsed) {
            report_handles(team, cpus, elapsed, false);
        });
    if (equal(startup.args, "siblings"))
        return siblings();
    if (equal(startup.args, "reclaim"))
        return run<Returns>(reclaim, report_returns);
    if (startup.args[0]) {
        line("usage: parallel [reclaim|handles|siblings]");
        return 1;
    }
    return run<Team>(worker, [](Team &, u32, u64 elapsed) { report(statistics(), elapsed); });
}
