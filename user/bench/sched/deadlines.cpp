#include "bench/affinity.hpp"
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
        const auto before = clock_ns();
        if (pin_cpu(target) != Status::ok || !benchmark::pinned(target) || clock_ns() < before)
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
    if (!benchmark::pinned(core))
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
        const auto before = clock_ns();
        if (ipc)
            result = loop.wait(event, delay);
        else
            sleep_ms(delay);
        const auto after = clock_ns();
        if (ipc && result != Status::timeout)
            return team.fail("IPC result");
        if (after < before || after - before < delay * monotonic::ms)
            return team.fail(ipc ? "early IPC" : "early sleep");
        if (cpu() != (i < rounds / 2 ? core : next))
            return team.fail("wrong owner");
        samples[i] = after - before - delay * monotonic::ms;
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

// Compare all three blocking interfaces to the same absolute clock.
bool fine() {
    u32 word{};
    EventLoop loop;
    Event event{};
    const auto past = Deadline::at_ns(clock_ns());
    if (loop.wait_until(event, past) != Status::timeout ||
        wait_word_until(word, 0, past) != Status::timeout ||
        wait_word_until(word, 1, past) != Status::conflict)
        return false;
    sleep_until(past);

    constexpr u64 delays[]{25'000, 100'000, 250'000, 750'000};
    constexpr unsigned samples = 96;
    u64 late[samples]{};
    const benchmark::Affinity original;
    if (!original)
        return false;
    ScopeExit restore{[&] { (void)original.apply(); }};
    const auto start = benchmark::timestamp();
    u64 previous = clock_ns();
    for (unsigned i = 0; i < samples; ++i) {
        if (!(i % 12) && pin_cpu((i / 12) % cpu_count()) != Status::ok)
            return false;
        const auto delay = delays[i % 4];
        const auto limit = Deadline::after_ns(delay);
        if (limit.absolute_ns() < previous + delay)
            return false;
        switch (i % 3) {
        case 0:
            sleep_until(limit);
            break;
        case 1:
            if (loop.wait_until(event, limit) != Status::timeout)
                return false;
            break;
        default:
            if (wait_word_until(word, 0, limit) != Status::timeout)
                return false;
        }
        previous = clock_ns();
        if (previous < limit.absolute_ns())
            return false;
        late[i] = previous - limit.absolute_ns();
    }
    const auto elapsed = benchmark::timestamp() - start;
    const auto rank = benchmark::percentiles(late, samples);
    Text<192> out;
    out.append("FINE PASS cpus=")
        .decimal(cpu_count())
        .append(" samples=")
        .decimal(samples)
        .append(" p50_ns=")
        .decimal(rank.p50)
        .append(" p95_ns=")
        .decimal(rank.p95)
        .append(" p99_ns=")
        .decimal(rank.p99)
        .append(" elapsed_tsc=")
        .decimal(elapsed)
        .append('\n');
    return !out.truncated() && print(out.c_str()) == Status::ok;
}

// Keep the observer asleep for the whole interval. Other CPUs may
// still run services or handle interrupts while the console is idle.
Result<u64> timer_count() {
    u64 total = 0;
    for (u32 cpu = 0; cpu < cpu_count(); ++cpu) {
        const auto stats = cpu_statistics(cpu);
        if (!stats)
            return std::unexpected(stats.error());
        total += stats->timer_irqs;
    }
    return total;
}

bool idle() {
    constexpr u64 delay = 150;
    const auto first = timer_count();
    const auto begin = clock_ns();
    const auto start = benchmark::timestamp();
    sleep_ms(delay);
    const auto stop = benchmark::timestamp();
    const auto end = clock_ns();
    const auto last = timer_count();
    if (!first || !last || *last <= *first || end < begin || end - begin < delay * monotonic::ms ||
        stop <= start)
        return false;
    Text<192> out;
    out.append("TIMERS PASS cpus=")
        .decimal(cpu_count())
        .append(" delay_ms=")
        .decimal(delay)
        .append(" stable=")
        .decimal(detail::clock_page().scale != 0)
        .append(" elapsed_ns=")
        .decimal(end - begin)
        .append(" irqs=")
        .decimal(*last - *first)
        .append(" elapsed_tsc=")
        .decimal(stop - start)
        .append('\n');
    return !out.truncated() && print(out.c_str()) == Status::ok;
}
} // namespace

int app_main(const abi::Startup &startup) {
    if (equal(startup.args, "fine")) {
        if (fine())
            return 0;
        line("FINE FAIL");
        return 1;
    }
    if (equal(startup.args, "idle")) {
        if (idle())
            return 0;
        line("TIMERS FAIL");
        return 1;
    }
    const auto cpus = cpu_count();
    const benchmark::Affinity original;
    if (!original || cpus < 2 || set_affinity(1) != Status::ok) {
        line("DEADLINES FAIL stage=setup");
        return 1;
    }
    ScopeExit restore{[&] { (void)original.apply(); }};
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
        if (helpers[i].start_on(run, &workers[i], i % cpus) != Status::ok) {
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
    Text<320> out;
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
        .decimal(rank.p50 / monotonic::ms)
        .append(" p95_ms=")
        .decimal(rank.p95 / monotonic::ms)
        .append(" p99_ms=")
        .decimal(rank.p99 / monotonic::ms)
        .append(" p50_ns=")
        .decimal(rank.p50)
        .append(" p95_ns=")
        .decimal(rank.p95)
        .append(" p99_ns=")
        .decimal(rank.p99)
        .append(" elapsed_tsc=")
        .decimal(team.elapsed)
        .append('\n');
    return !out.truncated() && print(out.c_str()) == Status::ok ? 0 : 1;
}
