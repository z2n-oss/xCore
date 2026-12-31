#pragma once
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/thread.hpp>

namespace benchmark::threadlife {
using namespace services;

inline constexpr usize samples = 256;

struct Handshake {
    u32 ready{}, release{};
    unsigned target;

    // Do not subtract TSC readings from different CPUs. For the entry
    // probe only, the creator observes a store at the start of user code.
    bool await(const u32 &word) const {
        const auto begin = clock_ms();
        for (u32 i = 0; !__atomic_load_n(&word, __ATOMIC_ACQUIRE); ++i) {
            if (!target)
                yield();
            else
                asm volatile("pause");
            if (!(i % 1024) && clock_ms() - begin >= 2000)
                return false;
        }
        return true;
    }
};

struct Trial {
    u64 creation[samples]{}, joining[samples]{}, lifetime[samples]{}, observed[samples]{};

    template <bool probe> static i32 worker(void *arg) {
        auto &state = *static_cast<Handshake *>(arg);
        if constexpr (probe) {
            __atomic_store_n(&state.ready, 1, __ATOMIC_RELEASE);
            if (!state.await(state.release))
                return 0;
        }
        if (cpu() != state.target || affinity() != (1ull << state.target) ||
            !__builtin_thread_pointer())
            return 0;
        return i32(thread_id());
    }

    template <bool probe> bool cycle(unsigned target, usize index) {
        Handshake state{.target = target};
        Thread child;
        const auto start = timestamp();
        if (child.start(worker<probe>, &state, 1ull << target) != Status::ok)
            return false;
        const auto created = timestamp();
        const auto id = child.id();
        if constexpr (probe) {
            const bool ok = state.await(state.ready);
            const auto seen = timestamp();
            __atomic_store_n(&state.release, 1, __ATOMIC_RELEASE);
            if (!ok || seen < created)
                return false;
            observed[index] = seen - start;
        }
        const auto code = child.join();
        const auto end = timestamp();
        if (!id || !code || u32(*code) != u32(id) || cpu() || created <= start || end <= created)
            return false;
        if constexpr (!probe) {
            creation[index] = created - start;
            joining[index] = end - created;
            lifetime[index] = end - start;
        }
        return true;
    }

    bool run(unsigned cpus, unsigned target) {
        for (usize i = 0; i < 8; ++i)
            if (!cycle<false>(target, i) || !cycle<true>(target, i))
                return false;

        const auto before = statistics();
        const auto begin = timestamp();
        for (usize i = 0; i < samples; ++i)
            if (!cycle<false>(target, i))
                return false;
        const auto end = timestamp();
        const auto after = statistics();
        if (end <= begin || after.threads != before.threads || after.handles != before.handles ||
            after.memory_objects != before.memory_objects ||
            after.demand_faults < before.demand_faults || after.tlb_batches < before.tlb_batches ||
            after.tlb_targets < before.tlb_targets)
            return false;

        // Keep the observation handshake out of ordinary create and join.
        for (usize i = 0; i < samples; ++i)
            if (!cycle<true>(target, i))
                return false;

        Text<576> row;
        row.append("THREADLIFE PASS cpus=")
            .decimal(cpus)
            .append(" target=")
            .decimal(target)
            .append(" samples=")
            .decimal(samples)
            .append(" probes=")
            .decimal(samples)
            .append(" elapsed_tsc=")
            .decimal(end - begin)
            .append(" populated=")
            .decimal(after.demand_faults - before.demand_faults)
            .append(" batches=")
            .decimal(after.tlb_batches - before.tlb_batches)
            .append(" targets=")
            .decimal(after.tlb_targets - before.tlb_targets);
        const auto report = [&](const char *prefix, u64 *series) {
            const auto p = percentiles(series, samples);
            row.append(' ')
                .append(prefix)
                .append("p50=")
                .decimal(p.p50)
                .append(' ')
                .append(prefix)
                .append("p95=")
                .decimal(p.p95)
                .append(' ')
                .append(prefix)
                .append("p99=")
                .decimal(p.p99);
        };
        report("", lifetime);
        report("create_", creation);
        report("join_", joining);
        report("seen_", observed);
        row.append('\n');
        return !row.truncated() && print(row.c_str()) == Status::ok;
    }
};

inline int measure(bool remote) {
    const auto cpus = statistics().cpus;
    if (cpus < 2 || cpus > abi::max_cpus || set_affinity(1) != Status::ok || cpu() ||
        !Trial{}.run(cpus, remote ? cpus - 1 : 0)) {
        line("THREADLIFE FAIL");
        return 1;
    }
    return 0;
}
} // namespace benchmark::threadlife
