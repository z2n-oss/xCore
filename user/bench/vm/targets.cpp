#include "bench/array.hpp"
#include "bench/layout.hpp"
#include "bench/measure.hpp"
#include "bench/vm/page.hpp"
#include "client/console.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;
constexpr u32 warmup = 16, samples = 128, rounds = warmup + samples;
constexpr u64 watchdog_ms = 10000;

struct alignas(64) Peer {
    u32 step{};
    u32 completed{};
};

struct Team {
    u32 cpus, targets;
    u32 stride{benchmark::page_stride(targets + 1)};
    u32 failed{};
    char stage[32]{};
    alignas(64) u32 phase{};
    benchmark::Column<Peer> peers{};
    abi::Statistics before{}, after{};
    alignas(64) u64 writer[samples]{};
    benchmark::Column<u64> gaps{};

    bool aborted() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }

    bool fail(u32 id, const char *why) {
        u32 none = 0;
        if (__atomic_compare_exchange_n(&failed, &none, id + 1, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE))
            copy_string(stage, sizeof(stage), why);
        return false;
    }

    // Keep each resident's active root and warmed translation throughout
    // the downgrade. A blocking barrier would remove it from the target set.
    bool wait(u32 id, const u32 &word, u32 step) {
        const auto until = clock_ms() + watchdog_ms;
        for (u32 n = 1; __atomic_load_n(&word, __ATOMIC_ACQUIRE) < step; ++n) {
            if (aborted())
                return false;
            if (n % 32768 == 0 && clock_ms() >= until)
                return fail(id, "barrier");
            asm volatile("pause" ::: "memory");
        }
        return !aborted();
    }

    bool gather(u32 step) {
        for (u32 i = 1; i < cpus; ++i)
            if (!wait(0, peers[i].step, step))
                return false;
        return true;
    }

    bool meet(u32 id, u32 step) {
        __atomic_store_n(&peers[id].step, step, __ATOMIC_RELEASE);
        return wait(id, phase, step);
    }
};

// Each observer has its own address space. Time fixed blocks of dependent
// additions and retain the largest gap per downgrade. Do not include the
// subsequent permission restoration or a wait for another participant.
bool observe(Team &team, u32 id) {
    const auto mask = 1ull << id;
    if (set_affinity(mask) != Status::ok || cpu() != id || affinity() != mask)
        return team.fail(id, "observer affinity");
    auto *gaps = team.gaps.data() + (id - team.targets - 1) * samples;
    memset(gaps, 0, samples * sizeof(u64));
    auto &peer = team.peers[id];
    for (u32 r = 0; r < rounds; ++r) {
        const auto step = 2 * r + 1;
        const auto until = clock_ms() + watchdog_ms;
        u64 longest = 0, blocks = 0, value = 0;
        auto prior = benchmark::timestamp();
        __atomic_store_n(&peer.step, step, __ATOMIC_RELEASE);
        do {
            for (unsigned i = 0; i < 128; ++i)
                asm volatile("addq $1, %0" : "+r"(value) : : "cc");
            const auto now = benchmark::timestamp();
            if (now <= prior)
                return team.fail(id, "observer clock");
            longest = max(longest, now - prior);
            prior = now;
            if (++blocks % 8192 == 0 && clock_ms() >= until)
                return team.fail(id, "observer timeout");
            if (team.aborted())
                return false;
        } while (__atomic_load_n(&team.phase, __ATOMIC_ACQUIRE) < step);
        if (cpu() != id || value != 128 * blocks)
            return team.fail(id, "observer work");
        if (r >= warmup)
            gaps[peer.completed++] = longest;
        if (!team.meet(id, step + 1))
            return false;
    }
    return true;
}

u64 tag(u32 round, u32 cpu) {
    return (u64(round + 1) << 32) | cpu;
}

struct Resident {
    Team *team;
    volatile u64 *words;
    u32 id;

    bool run() {
        if (cpu() != id || affinity() != (1ull << id))
            return team->fail(id, "resident affinity");
        const auto stride = team->stride;
        const auto other = (id + 1) % (team->targets + 1);
        for (u32 r = 0; r < rounds; ++r) {
            const auto step = 2 * r + 1;
            words[id * stride] = tag(r, id);
            if (!team->meet(id, step))
                return false;
            if (words[other * stride] != tag(r, other) || cpu() != id)
                return team->fail(id, "resident read");
            if (!team->meet(id, step + 1))
                return false;
            if (r >= warmup)
                ++team->peers[id].completed;
        }
        words[id * stride] = ~tag(rounds, id);
        return true;
    }
};

bool measure(Team &team, Mapping &page) {
    auto *words = page.data<volatile u64>();
    for (u32 r = 0; r < rounds; ++r) {
        const auto step = 2 * r + 1;
        words[0] = tag(r, 0);
        if (!team.gather(step))
            return false;
        const auto start = benchmark::timestamp();
        const auto status = page.protect(Access::read);
        const auto end = benchmark::timestamp();
        if (status != Status::ok || end <= start)
            return team.fail(0, "downgrade");
        __atomic_store_n(&team.phase, step, __ATOMIC_RELEASE);
        if (words[team.stride] != tag(r, 1) || cpu() != 0)
            return team.fail(0, "writer read");
        if (r >= warmup)
            team.writer[team.peers[0].completed++] = end - start;
        if (!team.gather(step + 1))
            return false;
        if (!r && detail::invoke(abi::Call::stats, page.address()) != i32(Status::fault))
            return team.fail(0, "writable after revoke");
        if (page.protect(Access::read_write) != Status::ok)
            return team.fail(0, "restore");
        // Take both snapshots before releasing any peer. Count both
        // permission changes while timing only the write revocation.
        if (r + 1 == warmup || r + 1 == rounds) {
            auto &snapshot = r + 1 == warmup ? team.before : team.after;
            if (detail::invoke(abi::Call::stats, detail::address(&snapshot)))
                return team.fail(0, "statistics");
        }
        __atomic_store_n(&team.phase, step + 1, __ATOMIC_RELEASE);
    }
    return true;
}

bool exercise(Team &team) {
    // Allocate after fork. The observers have no mapping of this page.
    auto page = Mapping::allocate(1);
    if (!page)
        return team.fail(0, "allocate");
    auto *words = page->data<volatile u64>();
    *words = 0;
    benchmark::Array<Resident> residents(team.targets + 1);
    benchmark::Array<Thread> helpers(team.targets + 1);
    if (!residents || !helpers)
        return team.fail(0, "resident storage");
    auto entry = [](void *arg) -> i32 { return static_cast<Resident *>(arg)->run() ? 0 : 1; };
    for (u32 id = 1; id <= team.targets; ++id) {
        residents[id] = {&team, words, id};
        if (helpers[id].start(entry, &residents[id], 1ull << id) != Status::ok)
            return team.fail(id, "create");
    }
    if (!measure(team, *page))
        return false;
    for (u32 id = 1; id <= team.targets; ++id) {
        auto child = helpers[id].join();
        if (!child || *child || words[id * team.stride] != ~tag(rounds, id))
            return team.fail(id, "resident exit");
    }
    return true;
}

bool report(Team &team, u64 &elapsed) {
    for (u32 id = 0; id < team.cpus; ++id)
        if (team.peers[id].completed != samples)
            return team.fail(id, "incomplete series");
    const auto &a = team.before;
    const auto &b = team.after;
    const auto batches = b.tlb_batches - a.tlb_batches;
    const auto targets = b.tlb_targets - a.tlb_targets;
    const auto ipis = b.tlb_ipis - a.tlb_ipis;
    const auto acks = b.tlb_acknowledged - a.tlb_acknowledged;
    const auto departures = b.tlb_departures - a.tlb_departures;
    // A timer can switch a pinned peer out before the target snapshot.
    if (!batches || batches > samples * 2 || targets > team.targets * batches || ipis < batches ||
        ipis > targets || targets != acks + departures)
        return team.fail(0, "shootdown counters");
    for (const auto ticks : team.writer)
        elapsed += ticks;
    const auto gaps = (team.cpus - team.targets - 1) * samples;
    const auto latency = benchmark::percentiles(team.writer, samples);
    const auto noise = benchmark::percentiles(team.gaps.data(), gaps);
    if (!latency.p50 || (gaps && !noise.p50))
        return team.fail(0, "empty timing");

    Text<320> row;
    row.append("targets")
        .decimal(team.targets)
        .append(" batches=")
        .decimal(batches)
        .append(" targets=")
        .decimal(targets)
        .append(" ipis=")
        .decimal(ipis)
        .append(" acks=")
        .decimal(acks)
        .append(" departures=")
        .decimal(departures)
        .append(" p50=")
        .decimal(latency.p50)
        .append(" p95=")
        .decimal(latency.p95)
        .append(" p99=")
        .decimal(latency.p99)
        .append(" gap_n=")
        .decimal(gaps)
        .append(" gap_p50=")
        .decimal(noise.p50)
        .append(" gap_p95=")
        .decimal(noise.p95)
        .append(" gap_p99=")
        .decimal(noise.p99)
        .append('\n');
    return (!row.truncated() && print(row.c_str()) == Status::ok) || team.fail(0, "output");
}
} // namespace

int app_main(const abi::Startup &) {
    const auto cpus = cpu_count();
    const auto original = affinity();
    benchmark::Layout layout{sizeof(Team)};
    const auto peers = layout.reserve<Peer>(cpus);
    const auto gaps = layout.reserve<u64>(cpus > 2 ? (cpus - 2) * samples : 0);
    auto object = create_memory(layout.pages());
    if (!object || cpus < 2 || cpus > abi::max_cpus || !benchmark::page_stride(cpus) || !original ||
        set_affinity(1) != Status::ok) {
        line("TARGETS FAIL stage=setup");
        return 1;
    }
    ScopeExit restore{[&] { (void)set_affinity(original); }};
    auto shared = Mapping::map(object->get(), true);
    if (!shared) {
        line("TARGETS FAIL stage=share");
        return 1;
    }
    object->reset();
    u64 elapsed = 0;
    for (u32 targets = 1; targets < cpus; ++targets) {
        auto &team = *::new (shared->data()) Team{cpus, targets};
        peers.bind(&team, team.peers);
        gaps.bind(&team, team.gaps);
        {
            benchmark::Array<u64> children(cpus);
            if (!children) {
                line("TARGETS FAIL stage=children");
                return 1;
            }
            ScopeExit reap{[&] {
                for (u32 id = targets + 1; id < cpus && children[id]; ++id) {
                    auto result = wait_process(children[id]);
                    if (!result || result->vector != -1 || result->code)
                        team.fail(id, "observer exit");
                }
            }};
            for (u32 id = targets + 1; id < cpus && !team.aborted(); ++id) {
                auto child = fork_process();
                if (!child) {
                    team.fail(id, "fork");
                    break;
                }
                if (!*child) {
                    reap.release();
                    return observe(team, id) ? 0 : 1;
                }
                children[id] = *child;
            }
            if (targets + 1 < cpus)
                yield(); // Let children leave the inherited CPU 0 affinity.
            if (!team.aborted())
                exercise(team);
        }
        if (team.aborted() || !report(team, elapsed)) {
            Text<128> error;
            line(error.append("TARGETS FAIL peers=")
                     .decimal(targets)
                     .append(" cpu=")
                     .decimal(team.failed - 1)
                     .append(" stage=")
                     .append(team.stage)
                     .c_str());
            return 1;
        }
    }
    Text<128> out;
    line(out.append("TARGETS PASS cpus=")
             .decimal(cpus)
             .append(" samples=")
             .decimal(samples)
             .append(" cases=")
             .decimal(cpus - 1)
             .append(" elapsed_tsc=")
             .decimal(elapsed)
             .c_str());
    return 0;
}
