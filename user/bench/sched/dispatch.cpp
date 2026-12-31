#include "bench/array.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/thread.hpp>

namespace {
using namespace services;
constexpr u32 rounds = 1024, trips = 256, moves = 32, unbound = 128;
constexpr u64 watchdog_ms = 10000;
constinit thread_local volatile u64 marker{};

enum class Scenario : u8 { alternate, move, transfer };
struct Team;

struct alignas(64) Worker {
    Team *team{};
    u32 index{};
    u32 completed{}, yields{};
};

// Only the two threads pinned to this CPU exchange the sequence word.
struct alignas(64) Pair {
    u32 turn{};
};

struct Team {
    static constexpr u32 stop = 1u << 31;
    u32 cpus;
    Scenario scenario;

    bool moving() const { return scenario == Scenario::move; }

    bool timing_transfers() const { return scenario == Scenario::transfer; }

    u32 iterations() const { return moving() ? moves : timing_transfers() ? trips : rounds; }

    benchmark::Array<Pair> pairs{scenario == Scenario::alternate ? cpus : 0};
    benchmark::Array<u64, 64> samples{moving() ? 0 : iterations() * 2 * cpus};
    u32 arrived{}, released{};
    const char *error{};
    u64 start{}, elapsed{};

    bool stopped() const { return __atomic_load_n(&error, __ATOMIC_ACQUIRE); }

    bool fail(const char *why) {
        const char *empty = nullptr;
        if (__atomic_compare_exchange_n(&error, &empty, why, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            __atomic_fetch_or(&arrived, stop, __ATOMIC_RELEASE);
            __atomic_fetch_or(&released, stop, __ATOMIC_RELEASE);
            wake_word(arrived);
            wake_word(released, 2 * cpus);
        }
        return false;
    }

    bool wait(u32 &word, u32 target) {
        for (;;) {
            const auto value = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
            if (value & stop)
                return false;
            if (value >= target)
                return true;
            const auto status = wait_word(word, value, watchdog_ms);
            if (status != Status::ok && status != Status::conflict &&
                __atomic_load_n(&word, __ATOMIC_ACQUIRE) == value)
                return fail("barrier");
        }
    }

    bool meet(u32 index, u32 phase) {
        const auto target = phase * (2 * cpus - 1);
        if (index) {
            if (__atomic_add_fetch(&arrived, 1, __ATOMIC_ACQ_REL) == target &&
                wake_word(arrived) < 0)
                return fail("arrival");
            return wait(released, phase);
        }
        if (!wait(arrived, target))
            return false;
        if (!moving()) {
            const auto stamp = benchmark::timestamp();
            if (phase == 1)
                start = stamp;
            else if (stamp > start)
                elapsed = stamp - start;
            else
                return fail("timer");
        }
        __atomic_fetch_add(&released, 1, __ATOMIC_RELEASE);
        return wake_word(released, 2 * cpus) >= 0 || fail("release");
    }
};

bool alternate(Worker &worker, u64 tid) {
    auto &team = *worker.team;
    const auto core = worker.index / 2;
    const auto side = worker.index % 2;
    auto &turn = team.pairs[core].turn;
    auto *times = team.samples.data() + worker.index * rounds;
    u32 calls = 0;

    // The follower may be released first. Never spin behind a peer on
    // the same CPU. The initial wait contributes no latency sample.
    for (unsigned i = 0; side && !__atomic_load_n(&turn, __ATOMIC_ACQUIRE); ++i) {
        if (i == 128 || team.stopped())
            return team.fail("start turn");
        yield();
        ++calls;
    }
    for (u32 i = 0; i < rounds; ++i) {
        const auto step = 2 * i + side;
        const auto tag = (u64(tid) << 32) | step;
        marker = tag;
        const auto begin = benchmark::timestamp();
        __atomic_store_n(&turn, step + 1, __ATOMIC_RELEASE);
        // A timer may interrupt a peer before it publishes its turn.
        // Count every yield, but credit a handoff only after the exact
        // acknowledgement. The last acknowledgement closes the pair.
        for (u32 attempt = 0;; ++attempt) {
            yield();
            ++calls;
            const auto seen = __atomic_load_n(&turn, __ATOMIC_ACQUIRE);
            if (seen == step + 2)
                break;
            if (seen != step + 1 || attempt == 127 || team.stopped())
                return team.fail("missed turn");
        }
        const auto end = benchmark::timestamp();
        if (end <= begin || marker != tag || cpu() != core || thread_id() != tid)
            return team.fail("resume");
        times[i] = end - begin;
        ++worker.completed;
    }
    if (!side)
        __atomic_store_n(&turn, 2 * rounds + 1, __ATOMIC_RELEASE);
    worker.yields = calls;
    return true;
}

bool migrate(Worker &worker, u64 tid) {
    auto &team = *worker.team;
    u32 idle{};
    for (u32 i = 0; i < moves; ++i) {
        const auto target = (worker.index / 2 + i + 1) % team.cpus;
        const auto mask = 1ull << target;
        const auto tag = (u64(tid) << 32) | i;
        marker = tag;
        if (team.stopped() || set_affinity(mask) != Status::ok || cpu() != target ||
            affinity() != mask)
            return team.fail("migration");
        if (i % 4 == 0) {
            if (wait_word(idle, 0, 1) != Status::timeout || wake_word(idle) != 0)
                return team.fail("expired wait");
        } else {
            yield();
        }
        if (marker != tag || cpu() != target || thread_id() != tid)
            return team.fail("migration state");
        ++worker.completed;
    }

    const auto all = (1ull << team.cpus) - 1;
    if (set_affinity(all) != Status::ok)
        return team.fail("unpin");
    if (!team.meet(worker.index, 2))
        return false;
    for (u32 i = 0; i < unbound; ++i) {
        const auto tag = (u64(tid) << 32) | (moves + i);
        marker = tag;
        yield();
        if (marker != tag || thread_id() != tid || cpu() >= team.cpus || affinity() != all)
            return team.fail("unbound state");
        ++worker.yields;
    }
    return true;
}

// Both timestamps belong to the same guest CPU. Exercise a full
// handoff in each direction, including a check of the running CPU
// independent of the read-only ring header.
bool transfer(Worker &worker, u64 tid) {
    auto &team = *worker.team;
    const auto home = worker.index / 2, next = (home + 1) % team.cpus;
    auto *times = team.samples.data() + worker.index * trips;
    const auto move_to = [](u32 target) {
        const auto mask = 1ull << target;
        return set_affinity(mask) == Status::ok && cpu() == target && affinity() == mask &&
               xc::detail::invoke(abi::Call::core) == target;
    };
    for (u32 i = 0; i < trips; ++i) {
        const auto tag = (u64(tid) << 32) | i;
        marker = tag;
        const auto start = benchmark::timestamp();
        if (team.stopped() || !move_to(next) || marker != tag || !move_to(home))
            return team.fail("round trip");
        const auto end = benchmark::timestamp();
        if (end <= start || marker != tag || thread_id() != tid)
            return team.fail("round trip state");
        times[i] = end - start;
        ++worker.completed;
    }
    return true;
}

i32 run(void *argument) {
    auto &worker = *static_cast<Worker *>(argument);
    auto &team = *worker.team;
    const auto tid = thread_id();
    const auto core = worker.index / 2;
    marker = tid;
    if (!tid || cpu() != core || affinity() != (1ull << core)) {
        team.fail("initial affinity");
        return 1;
    }
    if (!team.meet(worker.index, 1))
        return 1;
    const auto ok = team.moving()             ? migrate(worker, tid)
                    : team.timing_transfers() ? transfer(worker, tid)
                                              : alternate(worker, tid);
    return ok && team.meet(worker.index, team.moving() ? 3 : 2) ? 0 : 1;
}

// Begin with a single busy CPU. Widen the workers' masks while they
// are runnable. Extra CPUs must claim work even without a new wakeup.
bool spread(Team &team) {
    benchmark::Array<u32> seen(team.cpus);

    struct Load {
        u32 *seen;
        u32 done{};
    } load{seen.data()};

    const auto work = [](void *arg) -> i32 {
        auto &state = *static_cast<Load *>(arg);
        u32 last = 0;
        while (!__atomic_load_n(&state.done, __ATOMIC_ACQUIRE)) {
            const auto here = cpu();
            if (last != here) {
                __atomic_store_n(&state.seen[here], 1, __ATOMIC_RELEASE);
                last = here;
            }
            asm volatile("pause" ::: "memory");
        }
        return 0;
    };
    benchmark::Array<Thread> peers(team.cpus);
    if (!peers || !seen)
        return team.fail("spread storage");
    ScopeExit stop{[&] { __atomic_store_n(&load.done, 1, __ATOMIC_RELEASE); }};
    const auto all = (1u << team.cpus) - 1;
    for (unsigned i = 1; i < team.cpus; ++i)
        if (peers[i].start(work, &load, 1) != Status::ok)
            return team.fail("spread start");
    for (unsigned i = 1; i < team.cpus; ++i)
        if (set_affinity(all, peers[i].id()) != Status::ok)
            return team.fail("spread affinity");
    const auto until = clock_ms() + watchdog_ms;
    for (u32 i = 1; i < team.cpus; ++i)
        while (!__atomic_load_n(&seen[i], __ATOMIC_ACQUIRE)) {
            if (clock_ms() >= until)
                return team.fail("idle CPU");
            yield();
        }
    __atomic_store_n(&load.done, 1, __ATOMIC_RELEASE);
    for (unsigned i = 1; i < team.cpus; ++i) {
        auto outcome = peers[i].join();
        if (!outcome || *outcome)
            return team.fail("spread join");
    }
    return true;
}

bool exercise(Team &team) {
    const auto count = 2 * team.cpus;
    benchmark::Array<Worker> workers(count);
    benchmark::Array<Thread> helpers(count);
    if (!workers || !helpers)
        return team.fail("worker storage");
    workers[0] = {&team, 0};
    for (u32 i = 1; i < count; ++i) {
        workers[i] = {&team, i};
        if (helpers[i].start(run, &workers[i], 1ull << (i / 2)) != Status::ok) {
            team.fail("create");
            break;
        }
    }
    if (!team.stopped() && run(workers.data()))
        team.fail("main");
    for (u32 i = 1; i < count && helpers[i].id(); ++i) {
        const auto joined = helpers[i].join();
        if (!joined || *joined)
            team.fail("join");
    }
    if (team.stopped())
        return false;

    u32 completed = 0, calls = 0;
    for (u32 i = 0; i < count; ++i) {
        const auto &w = workers[i];
        if (w.completed != (team.iterations()) ||
            (team.moving() ? w.yields != unbound : !team.timing_transfers() && w.yields < rounds))
            return team.fail("starvation");
        completed += w.completed;
        calls += w.yields;
    }
    Text<240> out;
    out.append(team.moving()             ? "DISPATCH MOVE PASS cpus="
               : team.timing_transfers() ? "TRANSFER PASS cpus="
                                         : "DISPATCH PASS cpus=")
        .decimal(team.cpus)
        .append(" workers=")
        .decimal(count)
        .append(" rounds=")
        .decimal(team.iterations());
    if (team.moving()) {
        out.append(" migrations=").decimal(completed).append(" unbound=").decimal(calls);
    } else if (team.timing_transfers()) {
        out.append(" migrations=").decimal(2 * completed);
    } else {
        u32 handoffs = 0;
        for (u32 i = 0; i < team.cpus; ++i) {
            const auto turn = team.pairs[i].turn;
            if (turn != 2 * rounds + 1)
                return team.fail("final turn");
            handoffs += turn - 1;
        }
        out.append(" completed=")
            .decimal(completed)
            .append(" handoffs=")
            .decimal(handoffs)
            .append(" yields=")
            .decimal(calls);
    }
    if (!team.moving()) {
        const auto rank = benchmark::percentiles(team.samples.data(), completed);
        out.append(" p50=")
            .decimal(rank.p50)
            .append(" p95=")
            .decimal(rank.p95)
            .append(" p99=")
            .decimal(rank.p99)
            .append(" elapsed_tsc=")
            .decimal(team.elapsed);
    }
    out.append('\n');
    return (!out.truncated() && print(out.c_str()) == Status::ok) || team.fail("output");
}
} // namespace

int app_main(const abi::Startup &startup) {
    const auto cpus = cpu_count();
    const auto original = affinity();
    const auto scenario = equal(startup.args, "move")       ? Scenario::move
                          : equal(startup.args, "transfer") ? Scenario::transfer
                                                            : Scenario::alternate;
    Team team{cpus, scenario};
    if (!original || cpus < 2 || cpus > abi::max_cpus || set_affinity(1) != Status::ok) {
        line("DISPATCH FAIL stage=setup");
        return 1;
    }
    ScopeExit restore{[&] { (void)set_affinity(original); }};
    if (!team.samples || !team.pairs) {
        line("DISPATCH FAIL stage=storage");
        return 1;
    }
    if ((!team.moving() || spread(team)) && exercise(team))
        return 0;
    line(Text<96>{}.append("DISPATCH FAIL stage=").append(team.error).c_str());
    return 1;
}
