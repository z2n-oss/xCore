#include "measure.hpp"
#include "protocol.hpp"
#include <xc/objects.hpp>
#include <xc/ownership.hpp>
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;
constexpr u32 rounds = 16;
constexpr u32 pages = 256;
constexpr u64 watchdog_ms = 10000;

// Every stage gets its own arrival mask. Fast peers can enter the next
// stage without resetting a word that another process may still be reading.
struct Team {
    static constexpr u32 sleeping = 1u << 30, stopped = 1u << 31;
    static_assert(abi::max_cpus < 30);

    struct alignas(64) Gate {
        u32 word;
        u32 running;
        u32 ready;
    };

    Gate gates[rounds + 2];
    u32 failed;
    u32 lane;
    char stage[32];

    bool aborted() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }

    bool fail(u32 id, const char *reason) {
        if (!__atomic_exchange_n(&failed, 1, __ATOMIC_ACQ_REL)) {
            // Only the first failed process reports its cause. The parent
            // reads the diagnostic after waiting for every launched child.
            lane = id;
            copy_string(stage, sizeof(stage), reason);
            for (auto &gate : gates) {
                if (__atomic_fetch_or(&gate.word, stopped, __ATOMIC_RELEASE) & sleeping)
                    wake_word(gate.word, abi::max_cpus);
            }
        }
        return false;
    }

    bool arrive(u32 index, u32 id, u32 cpus) {
        auto &word = gates[index].word;
        const u32 all = (1u << cpus) - 1;
        auto value = __atomic_or_fetch(&word, 1u << id, __ATOMIC_ACQ_REL);
        if ((value & all) == all && (value & sleeping) && wake_word(word, cpus) < 0)
            return fail(id, "wake");
        // Avoid a kernel round trip for nearby arrivals. Once a sleeper
        // advertises itself, either the last arrival wakes it or wait_word
        // observes the intervening change. The timeout catches a lost peer.
        for (unsigned spins = 0; !(value & stopped) && (value & all) != all; ++spins) {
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
        if (!index || index > rounds)
            return true;
        // A wake only makes a peer runnable. First wait for every worker
        // to resume in user mode, then have each acknowledge that it saw
        // the whole team before anyone issues the snapshot syscall.
        const auto deadline = clock_ms() + watchdog_ms;
        auto meet = [&](u32 &mask, const char *stage) {
            auto seen = __atomic_or_fetch(&mask, 1u << id, __ATOMIC_ACQ_REL);
            // Keep the launch poll in guest user mode. In particular, a
            // long PAUSE loop can cause a VM exit just before the walk.
            for (unsigned spins = 0; seen != all; ++spins) {
                if ((spins & 8191) == 8191) {
                    if (aborted())
                        return false;
                    if (clock_ms() >= deadline)
                        return fail(id, stage);
                }
                seen = __atomic_load_n(&mask, __ATOMIC_ACQUIRE);
            }
            return !aborted();
        };
        return meet(gates[index].running, "resume") && meet(gates[index].ready, "launch");
    }
};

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
        auto ping = message(Op::ping);
        const auto cookie = tag(id, round, 0);
        ping.args[0] = cookie;
        ping.args[1] = environment().pid;
        if (loop.post(service(echo), cookie, ping) != Status::ok || loop.flush() != Status::ok)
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
} // namespace

int app_main(const abi::Startup &) {
    const auto cpus = statistics().cpus;
    auto object = create_memory(1);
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
    auto &team = *::new (shared->data()) Team{};
    u64 elapsed{};
    {
        u32 children[abi::max_cpus]{};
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
                return worker(team, id, cpus, elapsed) ? 0 : 1;
            }
            children[id] = *pid;
        }
        const auto mask = affinity();
        if (!team.aborted() && worker(team, 0, cpus, elapsed) && affinity() != mask)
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
    report(statistics(), elapsed);
    return 0;
}
