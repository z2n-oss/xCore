#include "bench/affinity.hpp"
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
constexpr u32 cancelled = 1u << 31;

using benchmark::pinned;

struct Worker {
    u32 core;
    u64 last{};
    u64 pages[4]{};

    static i32 run(void *arg) {
        auto &self = *static_cast<Worker *>(arg);
        const auto id = thread_id();
        const auto rings = current_rings();
        self.pages[0] = detail::address(&id);
        self.pages[1] = detail::address(__builtin_thread_pointer());
        self.pages[2] = detail::address(rings.submissions);
        self.pages[3] = detail::address(rings.completions);
        return pinned(self.core) ? i32(id) : 0;
    }

    bool reclaimed() const {
        if (detail::invoke(abi::Call::join, last) != i32(Status::invalid))
            return false;
        for (auto address : pages)
            if (!address ||
                protect_range(align_down(address), page_size, Access::none) != Status::missing)
                return false;
        return true;
    }
};

struct alignas(64) Lane {
    u64 elapsed{};
    u32 completed{}, progress{};
    bool late_start{};
};

bool await(u32 &word, u32 target) {
    const auto deadline = clock_ms() + 8000;
    for (;;) {
        const auto count = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
        if (count >= target)
            return count == target;
        const auto now = clock_ms();
        if (now >= deadline)
            return false;
        const auto status = wait_word(word, count, deadline - now);
        if (status != Status::ok && status != Status::conflict)
            return false;
    }
}

struct Group {
    u32 cpus;
    u32 arrivals{}, phase{};
    alignas(64) u32 finished{};
    benchmark::Column<Lane> lanes{};
    benchmark::Column<u64> samples{};

    void cancel() {
        for (auto *word : {&arrivals, &phase}) {
            __atomic_fetch_or(word, cancelled, __ATOMIC_RELEASE);
            wake_word(*word, cpus);
        }
    }

    bool arrive(u32 step) {
        const auto target = step * cpus;
        const auto count = __atomic_add_fetch(&arrivals, 1, __ATOMIC_ACQ_REL);
        // Leave the controller asleep on CPU 0 until the last lane arrives.
        return count <= target && (count < target || wake_word(arrivals) >= 0) &&
               await(phase, step);
    }

    bool release() {
        const auto step = __atomic_add_fetch(&phase, 1, __ATOMIC_RELEASE);
        return !(step & cancelled) && wake_word(phase, cpus) >= 0;
    }

    [[gnu::noinline]] bool churn(Worker &worker, u32 count) {
        const auto core = worker.core;
        auto &lane = lanes[core];
        // A descheduled vCPU may miss the whole overlap window. Keep the
        // rejection and distinguish a late start from a delayed first join.
        lane = {.late_start = __atomic_load_n(&finished, __ATOMIC_ACQUIRE) != 0};
        const auto begin = benchmark::timestamp();
        for (u32 i = 0; i < count; ++i) {
            Thread child;
            const auto start = benchmark::timestamp();
            if (child.start_on(Worker::run, &worker, core) != Status::ok)
                return false;
            const auto id = child.id();
            const auto result = child.join();
            const auto end = benchmark::timestamp();
            if (!id || id == worker.last || !result || u32(*result) != u32(id) || end <= start ||
                !pinned(core))
                return false;
            worker.last = id;
            samples[core * rounds + i] = end - start;
            ++lane.completed;
            // Count only joins whose completion preceded the first finish publication.
            if (!__atomic_load_n(&finished, __ATOMIC_ACQUIRE))
                ++lane.progress;
        }
        __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
        const auto stop = benchmark::timestamp();
        lane.elapsed = stop - begin;
        return stop > begin;
    }

    bool participate(u32 core) {
        Worker worker{core};
        return pin_cpu(core) == Status::ok && pinned(core) && arrive(1) && churn(worker, 8) &&
               arrive(2) && churn(worker, rounds) && arrive(3) && worker.reclaimed();
    }

    bool measure(u32 step, u64 &elapsed) {
        __atomic_store_n(&finished, 0, __ATOMIC_RELAXED);
        const auto start = benchmark::timestamp();
        if (!release() || !await(arrivals, (step + 1) * cpus))
            return false;
        const auto end = benchmark::timestamp();
        elapsed = end - start;
        return end > start && pinned(0);
    }
};

struct Population {
    u64 processes, threads, handles, objects, in_flight, pages;
    bool operator==(const Population &) const = default;
};

// Reuse one stack frame for both snapshots. The warmup must already have
// faulted in any private pages that the statistics syscall writes to.
[[gnu::noinline]] Population population(bool pages) {
    const auto s = statistics();
    return {s.processes,      s.threads,   s.handles,
            s.memory_objects, s.in_flight, pages ? s.free_pages : 0};
}

bool run(Group &group, const Population &initial, u64 &elapsed) {
    benchmark::Array<u64> children(group.cpus);
    if (!children)
        return false;
    ScopeExit reap{[&] {
        group.cancel();
        for (auto pid : children)
            if (pid)
                (void)wait_process(pid);
    }};
    for (u32 core = 0; core < group.cpus; ++core) {
        auto child = fork_process();
        if (!child)
            return false;
        if (!*child) {
            const bool ok = group.participate(core);
            if (!ok)
                group.cancel();
            exit_process(ok ? i32(core + 1) : 0);
        }
        children[core] = *child;
    }
    if (!await(group.arrivals, group.cpus))
        return false;
    const auto ready = population(false);
    if (ready.threads != initial.threads + group.cpus ||
        ready.processes != initial.processes + group.cpus || !group.measure(1, elapsed))
        return false;
    // Hold every child at the same barrier before and after the timed run.
    const auto before = population(true);
    if (before.threads != ready.threads || !group.measure(2, elapsed))
        return false;
    if (population(true) != before || !group.release())
        return false;
    for (u32 i = 0; i < group.cpus; ++i) {
        const auto child = wait_process(children[i]);
        children[i] = 0;
        if (!child || child->vector != -1 || child->code != i32(i + 1))
            return false;
    }
    reap.release();
    return true;
}

bool exercise() {
    const auto cpus = cpu_count();
    if (cpus < 2 || set_affinity(1) != Status::ok || !pinned(0))
        return false;
    const auto initial = population(false);
    benchmark::Layout layout{sizeof(Group)};
    const auto lanes = layout.reserve<Lane>(cpus);
    const auto samples = layout.reserve<u64>(cpus * rounds);
    auto region = create_memory(layout.pages());
    if (!region)
        return false;
    auto mapping = Mapping::map(region->get(), true);
    if (!mapping)
        return false;
    region->reset();
    auto &group = *::new (mapping->data()) Group{cpus};
    lanes.bind(&group, group.lanes);
    samples.bind(&group, group.samples);
    u64 elapsed{};
    if (!run(group, initial, elapsed))
        return false;
    u64 slowest{};
    u32 completed{}, least = rounds;
    for (u32 i = 0; i < cpus; ++i) {
        const auto &lane = group.lanes[i];
        if (!lane.progress) {
            Text<152> reason;
            reason.append("lifegroup no overlap cpu=")
                .decimal(i)
                .append(" late_start=")
                .decimal(lane.late_start)
                .append(" first_join_tsc=")
                .decimal(group.samples[i * rounds])
                .append(" lane_tsc=")
                .decimal(lane.elapsed)
                .append('\n');
            (void)print(reason.c_str());
            return false;
        }
        completed += lane.completed;
        least = min(least, lane.progress);
        slowest = max(slowest, lane.elapsed);
    }
    if (completed != cpus * rounds || slowest > elapsed)
        return false;
    const auto rank = benchmark::percentiles(group.samples.data(), completed);
    const auto longest = group.samples[completed - 1];
    if (mapping->unmap() != Status::ok || population(false) != initial)
        return false;
    Text<352> text;
    text.append("LIFEGROUP PASS cpus=")
        .decimal(cpus)
        .append(" rounds=")
        .decimal(rounds)
        .append(" completed=")
        .decimal(completed)
        .append(" min_progress=")
        .decimal(least)
        .append(" elapsed_tsc=")
        .decimal(elapsed)
        .append(" slowest_tsc=")
        .decimal(slowest)
        .append(" lifetimes_per_gtsc=")
        .decimal(completed * 1000000000ull / elapsed)
        .append(" p50=")
        .decimal(rank.p50)
        .append(" p95=")
        .decimal(rank.p95)
        .append(" p99=")
        .decimal(rank.p99)
        .append(" max_tsc=")
        .decimal(longest)
        .append('\n');
    return !text.truncated() && print(text.c_str()) == Status::ok;
}
} // namespace

int app_main(const abi::Startup &) {
    if (exercise())
        return 0;
    line("LIFEGROUP FAIL");
    return 1;
}
