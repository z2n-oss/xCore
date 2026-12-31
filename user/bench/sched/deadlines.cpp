#include "bench/array.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/thread.hpp>

namespace {
using namespace services;
constexpr u32 rounds = 24;
constexpr u64 watchdog_ms = 15000;
static_assert(rounds % 8 == 0);

struct Team {
    static constexpr u32 cancelled = 1u << 31;
    u32 cpus;
    benchmark::Array<u64, 64> lateness{rounds * cpus};
    u32 arrived{}, phase{};
    const char *error{};
    u64 start{}, elapsed{};

    bool fail(const char *why) {
        const char *empty = nullptr;
        if (__atomic_compare_exchange_n(&error, &empty, why, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            __atomic_fetch_or(&arrived, cancelled, __ATOMIC_RELEASE);
            __atomic_fetch_or(&phase, cancelled, __ATOMIC_RELEASE);
            wake_word(arrived);
            wake_word(phase, 2 * cpus);
        }
        return false;
    }

    bool wait(u32 &word, u32 target) {
        for (;;) {
            const auto seen = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
            if (seen & cancelled)
                return false;
            if (seen >= target)
                return true;
            const auto status = wait_word(word, seen, 2 * watchdog_ms);
            if (status != Status::ok && status != Status::conflict &&
                __atomic_load_n(&word, __ATOMIC_ACQUIRE) == seen)
                return fail("barrier");
        }
    }

    bool meet(u32 id, u32 step) {
        // All helpers arrive before the start. Only timed workers arrive
        // again. The CPU-bound threads run until CPU 0 ends the window.
        const auto helpers = 2 * cpus - 1;
        const auto target = step == 1 ? helpers : helpers + cpus - 1;
        if (id) {
            if (__atomic_add_fetch(&arrived, 1, __ATOMIC_ACQ_REL) == target &&
                wake_word(arrived) < 0)
                return fail("arrival");
            return wait(phase, step);
        }
        if (!wait(arrived, target))
            return false;
        const auto stamp = benchmark::timestamp();
        if (step == 1)
            start = stamp;
        else if (stamp > start)
            elapsed = stamp - start;
        else
            return fail("timestamp");
        __atomic_fetch_add(&phase, 1, __ATOMIC_RELEASE);
        return wake_word(phase, helpers) >= 0 || fail("release");
    }
};

struct alignas(64) Worker {
    Team *team{};
    u32 id{}, sleeps{}, timeouts{}, migrations{};

    bool move(u32 target) {
        const auto mask = 1ull << target;
        if (set_affinity(mask) != Status::ok || cpu() != target || affinity() != mask)
            return team->fail("migration");
        ++migrations;
        return true;
    }
};

// No yields or blocking calls. A timer must preempt this thread for its
// sibling to run. The clock is read from the shared guest clock page.
bool load(Team &team) {
    const auto until = clock_ms() + watchdog_ms;
    u64 spins = 0;
    while (__atomic_load_n(&team.phase, __ATOMIC_ACQUIRE) == 1) {
        asm volatile("pause" ::: "memory");
        if (++spins % 1024 == 0 && clock_ms() >= until)
            exit_process(125);
    }
    return spins || team.fail("starved load");
}

bool exercise(Worker &worker) {
    auto &team = *worker.team;
    const auto id = worker.id;
    const auto core = id % team.cpus;
    if (cpu() != core || affinity() != (1ull << core))
        return team.fail("initial affinity");
    if (!team.meet(id, 1))
        return false;
    if (id >= team.cpus)
        return load(team);

    EventLoop loop;
    Event event;
    const auto next = (core + 1) % team.cpus;
    auto *samples = team.lateness.data() + id * rounds;
    // Exercise both sides of a 5 ms tick. Each worker uses every delay
    // for both sleep and empty IPC before and after changing CPUs.
    constexpr u64 delays[]{1, 5, 6, 5};
    for (u32 i = 0; i < rounds; ++i) {
        if (__atomic_load_n(&team.phase, __ATOMIC_ACQUIRE) != 1)
            return false;
        if (i == rounds / 2 && !worker.move(next))
            return false;
        const bool ipc = (i + id + i / 4) % 2;
        const auto delay = delays[i % 4];
        auto result = Status::ok;
        const auto before = clock_ms();
        if (ipc)
            result = loop.wait(event, delay);
        else
            sleep_ms(delay);
        const auto after = clock_ms();
        if (ipc && result != Status::timeout)
            return team.fail("IPC result");
        if (after < before || after - before < delay)
            return team.fail(ipc ? "early IPC" : "early sleep");
        if (cpu() != (i < rounds / 2 ? core : next))
            return team.fail("wrong owner");
        samples[i] = after - before - delay;
        worker.timeouts += ipc;
        worker.sleeps += !ipc;
    }
    if (loop.try_pop(event))
        return team.fail("unexpected completion");
    return worker.move(core) && team.meet(id, 2);
}

i32 run(void *argument) {
    return exercise(*static_cast<Worker *>(argument)) ? 0 : 1;
}
} // namespace

int app_main(const abi::Startup &) {
    const auto cpus = cpu_count();
    const auto original = affinity();
    if (!original || cpus < 2 || cpus > abi::max_cpus || set_affinity(1) != Status::ok) {
        line("DEADLINES FAIL stage=setup");
        return 1;
    }
    ScopeExit restore{[&] { (void)set_affinity(original); }};
    Team team{cpus};
    benchmark::Array<Worker> workers(2 * cpus);
    benchmark::Array<Thread> helpers(2 * cpus);
    if (!team.lateness || !workers || !helpers) {
        line("DEADLINES FAIL stage=storage");
        return 1;
    }
    workers[0] = {&team, 0};
    for (u32 i = 1; i < 2 * cpus; ++i) {
        workers[i] = {&team, i};
        if (helpers[i].start(run, &workers[i], 1ull << (i % cpus)) != Status::ok) {
            team.fail("create");
            break;
        }
    }
    if (!__atomic_load_n(&team.error, __ATOMIC_ACQUIRE) && !exercise(workers[0]))
        team.fail("main");
    for (u32 i = 1; i < 2 * cpus && helpers[i].id(); ++i) {
        auto joined = helpers[i].join();
        if (!joined || *joined)
            team.fail("join");
    }
    u32 sleeps = 0, timeouts = 0, migrations = 0;
    for (u32 i = 0; i < cpus; ++i) {
        const auto &worker = workers[i];
        if (worker.sleeps != rounds / 2 || worker.timeouts != rounds / 2 || worker.migrations != 2)
            team.fail("progress");
        sleeps += worker.sleeps;
        timeouts += worker.timeouts;
        migrations += worker.migrations;
    }
    if (team.error) {
        line(Text<96>{}.append("DEADLINES FAIL stage=").append(team.error).c_str());
        return 1;
    }
    const auto rank = benchmark::percentiles(team.lateness.data(), sleeps + timeouts);
    Text<240> out;
    out.append("DEADLINES PASS cpus=")
        .decimal(cpus)
        .append(" rounds=")
        .decimal(rounds)
        .append(" sleeps=")
        .decimal(sleeps)
        .append(" timeouts=")
        .decimal(timeouts)
        .append(" migrations=")
        .decimal(migrations)
        .append(" p50_ms=")
        .decimal(rank.p50)
        .append(" p95_ms=")
        .decimal(rank.p95)
        .append(" p99_ms=")
        .decimal(rank.p99)
        .append(" elapsed_tsc=")
        .decimal(team.elapsed)
        .append('\n');
    return !out.truncated() && print(out.c_str()) == Status::ok ? 0 : 1;
}
