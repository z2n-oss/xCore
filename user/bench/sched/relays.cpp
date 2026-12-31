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
constexpr u64 watchdog_ms = 10000;

struct alignas(64) Inbox {
    u32 word{};
    u64 token{};
};

struct alignas(64) Counts {
    u64 pid{};
    u32 waits{}, wakes{}, retries{}, timeouts{};
};

struct Team {
    static constexpr u32 cancelled = 1u << 31;
    u32 cpus;
    u32 arrived{}, phase{}, failed{}, iteration{};
    char stage[32]{};
    benchmark::Column<Inbox> inbox{};
    benchmark::Column<Counts> counts{};
    benchmark::Column<u64> samples{};

    bool aborted() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }

    bool fail(u32 id, const char *why, u32 round = 0) {
        u32 none = 0;
        if (__atomic_compare_exchange_n(&failed, &none, id + 1, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            iteration = round;
            copy_string(stage, sizeof(stage), why);
            const auto cancel = [&](u32 &word) {
                __atomic_fetch_or(&word, cancelled, __ATOMIC_RELEASE);
                wake_word(word, cpus);
            };
            cancel(arrived);
            cancel(phase);
            for (u32 i = 0; i < cpus; ++i)
                cancel(inbox[i].word);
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
                return fail(id, "barrier");
        }
    }

    // CPU 0 measures both ends. Children stay alive until the last
    // participant finishes, keeping process teardown out of the interval.
    bool meet(u32 id, u32 step, u64 &elapsed) {
        const auto target = step * (cpus - 1);
        if (id) {
            if (__atomic_add_fetch(&arrived, 1, __ATOMIC_ACQ_REL) == target &&
                wake_word(arrived) < 0)
                return fail(id, "arrival");
            return wait(id, phase, step);
        }
        if (!wait(id, arrived, target))
            return false;
        const auto stamp = benchmark::timestamp();
        if (step == 1)
            elapsed = stamp;
        else if (stamp > elapsed)
            elapsed = stamp - elapsed;
        else
            return fail(id, "timestamp");
        __atomic_fetch_add(&phase, 1, __ATOMIC_RELEASE);
        return wake_word(phase, cpus) >= 0 || fail(id, "release");
    }
};

u64 tag(u64 source_pid, u32 destination, u32 round) {
    return (u64(source_pid) << 32) | (destination << 16) | round;
}

bool relay(Team &team, Team &alias, u32 id, u64 &elapsed) {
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

    // Adjacent pairs pass one token. With an odd CPU count the last
    // group has three members, including for the three-CPU configuration.
    const bool triple = (team.cpus & 1) && id >= team.cpus - 3;
    const auto head = triple ? team.cpus - 3 : id & ~1u;
    const auto last = head + (triple ? 2u : 1u);
    const auto next = id == last ? head : id + 1;
    const auto previous = id == head ? last : id - 1;
    auto &in = team.inbox[id];
    auto &out = alias.inbox[next];
    auto &counts = team.counts[id];
    counts.pid = environment().pid;
    auto *samples = team.samples.data() + (head / 2) * rounds;
    if (id == head)
        memset(samples, 0, rounds * sizeof(u64));

    // Expire a wait on the exact word about to be reused. The alternate
    // address must find no stale waiter after the timeout.
    const auto before = clock_ms();
    if (wait_word(in.word, 0, 1) != Status::timeout || clock_ms() <= before ||
        wake_word(alias.inbox[id].word) != 0)
        return team.fail(id, "expiry");
    ++counts.timeouts;
    if (!team.meet(id, 1, elapsed))
        return false;

    const auto sender = team.counts[previous].pid;
    // Only cancellation changes the wait word. Each normal receive must
    // block and each send must actually wake its peer. Publish the token
    // separately so an early arrival cannot bypass a kernel wait.
    const auto send = [&](u32 round) {
        __atomic_store_n(&out.token, tag(counts.pid, next, round), __ATOMIC_RELEASE);
        const auto until = clock_ms() + watchdog_ms;
        for (u32 attempt = 1; attempt <= (1u << 18); ++attempt) {
            const auto result = wake_word(out.word);
            if (result == 1) {
                ++counts.wakes;
                return true;
            }
            if (result != 0)
                return team.fail(id, "wake", round);
            if (team.aborted())
                return false;
            if (clock_ms() >= until)
                break;
            ++counts.retries;
            if (attempt % 16 == 0)
                yield();
            else
                for (unsigned i = 0; i < 16; ++i)
                    asm volatile("pause" ::: "memory");
        }
        return team.fail(id, "peer not waiting", round);
    };

    for (u32 round = 1; round <= rounds; ++round) {
        const auto start = id == head ? benchmark::timestamp() : 0;
        if (id == head && !send(round))
            return false;
        if (wait_word(in.word, 0, watchdog_ms) != Status::ok)
            return team.fail(id, "wait", round);
        if (__atomic_load_n(&in.token, __ATOMIC_ACQUIRE) != tag(sender, id, round))
            return team.fail(id, "token", round);
        ++counts.waits;
        if (id == head) {
            const auto end = benchmark::timestamp();
            if (end <= start)
                return team.fail(id, "round clock", round);
            samples[round - 1] = end - start;
        } else if (!send(round)) {
            return false;
        }
        if (cpu() != id || affinity() != mask)
            return team.fail(id, "migration", round);
    }
    return team.meet(id, 2, elapsed);
}

bool report(Team &team, Team &alias, u64 elapsed) {
    u32 waits = 0, wakes = 0, retries = 0, timeouts = 0;
    for (u32 id = 0; id < team.cpus; ++id) {
        const auto &counts = team.counts[id];
        if (!counts.pid || counts.waits != rounds || counts.wakes != rounds ||
            counts.timeouts != 1 || wake_word(alias.inbox[id].word) != 0)
            return team.fail(id, "accounting");
        for (u32 prior = 0; prior < id; ++prior)
            if (team.counts[prior].pid == counts.pid)
                return team.fail(id, "duplicate process");
        waits += counts.waits;
        wakes += counts.wakes;
        retries += counts.retries;
        timeouts += counts.timeouts;
    }
    const auto groups = team.cpus / 2;
    const auto rank = benchmark::percentiles(team.samples.data(), groups * rounds);
    Text<240> text;
    text.append("RELAYS PASS cpus=")
        .decimal(team.cpus)
        .append(" groups=")
        .decimal(groups)
        .append(" rounds=")
        .decimal(rounds)
        .append(" waits=")
        .decimal(waits)
        .append(" wakes=")
        .decimal(wakes)
        .append(" retries=")
        .decimal(retries)
        .append(" timeouts=")
        .decimal(timeouts)
        .append(" p50=")
        .decimal(rank.p50)
        .append(" p95=")
        .decimal(rank.p95)
        .append(" p99=")
        .decimal(rank.p99)
        .append(" elapsed_tsc=")
        .decimal(elapsed)
        .append('\n');
    return (!text.truncated() && print(text.c_str()) == Status::ok) || team.fail(0, "output");
}
} // namespace

int app_main(const abi::Startup &) {
    const auto cpus = cpu_count();
    benchmark::Layout layout{sizeof(Team)};
    const auto boxes = layout.reserve<Inbox>(cpus);
    const auto counts = layout.reserve<Counts>(cpus);
    const auto samples = layout.reserve<u64>(cpus / 2 * rounds);
    auto object = create_memory(layout.pages());
    if (cpus < 2 || cpus > abi::max_cpus || !object) {
        line("RELAYS FAIL stage=setup");
        return 1;
    }
    auto mapping = Mapping::map(object->get(), true);
    auto second = Mapping::map(object->get(), true);
    if (!mapping || !second || mapping->address() == second->address()) {
        line("RELAYS FAIL stage=alias");
        return 1;
    }
    object->reset();
    auto &team = *::new (mapping->data()) Team{cpus};
    boxes.bind(&team, team.inbox);
    counts.bind(&team, team.counts);
    samples.bind(&team, team.samples);
    auto &alias = *second->data<Team>();
    u64 elapsed{};
    {
        benchmark::Array<u64> children(cpus);
        if (!children) {
            line("RELAYS FAIL stage=children");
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
                return relay(team, alias, id, elapsed) ? 0 : 1;
            }
            children[id] = *pid;
        }
        if (!team.aborted())
            relay(team, alias, 0, elapsed);
    }
    if (!team.aborted() && report(team, alias, elapsed))
        return 0;
    Text<128> error;
    line(error.append("RELAYS FAIL cpu=")
             .decimal(team.failed - 1)
             .append(" stage=")
             .append(team.stage)
             .append(" round=")
             .decimal(team.iteration)
             .c_str());
    return 1;
}
