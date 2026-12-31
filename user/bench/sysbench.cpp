#include "bench/affinity.hpp"
#include "measure.hpp"
#include "sched/thread_base.hpp"
#include "sched/threadlife.hpp"
#include "client/console.hpp"
#include "protocol/echo.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;
using abi::Call;
using detail::invoke;

constexpr usize samples = 1024;
constexpr usize iterations = 4096;

// Measure the timer pair with a live return value and no transition.
i64 timer_only() {
    i64 value = 0;
    asm volatile("" : "+a"(value)::"memory");
    return value;
}

class Series {
    u64 ticks_[samples];

    [[gnu::cold]] static bool failed(const char *name, const char *stage, i64 value) {
        Text<112> diagnostic;
        line(diagnostic.append("failed op=")
                 .append(name)
                 .append(" stage=")
                 .append(stage)
                 .append(" result=")
                 .hex(u64(value))
                 .c_str());
        return false;
    }

    bool report(const char *name, u64 elapsed) {
        // Sort outside the measured interval and use nearest-rank percentiles.
        for (usize gap = samples / 2; gap; gap /= 2) {
            for (usize i = gap; i < samples; ++i) {
                const auto value = ticks_[i];
                auto at = i;
                while (at >= gap && ticks_[at - gap] > value) {
                    ticks_[at] = ticks_[at - gap];
                    at -= gap;
                }
                ticks_[at] = value;
            }
        }
        const auto percentile = [&](usize p) { return ticks_[(samples * p + 99) / 100 - 1]; };
        Text<192> row;
        row.append("syscall op=")
            .append(name)
            .append(" cpu=0 n=")
            .decimal(samples)
            .append(" p50=")
            .decimal(percentile(50))
            .append(" p95=")
            .decimal(percentile(95))
            .append(" p99=")
            .decimal(percentile(99))
            .append(" loop_n=")
            .decimal(iterations)
            .append(" loop_tsc=")
            .decimal(elapsed)
            .append('\n');
        return !row.truncated() && print(row.c_str()) == Status::ok;
    }

    static constexpr auto ok = [](i64 value) { return value == 0; };

  public:
    template <class Operation, class Check = decltype(ok)>
    bool measure(const char *name, Operation call, Check valid = ok) {
        for (unsigned i = 0; i < 64; ++i) {
            const auto result = call();
            if (!valid(result))
                return failed(name, "warmup", result);
        }

        // Retain timer overhead and preemption in the distribution. Check the
        // result after timing each individual call.
        for (auto &sample : ticks_) {
            const auto start = benchmark::timestamp();
            const auto result = call();
            const auto end = benchmark::timestamp();
            if (end < start || !valid(result))
                return failed(name, "sample", result);
            sample = end - start;
        }
        // A separate tight loop amortizes the timer pair. This total includes
        // the per-call result check and loop control.
        const auto start = benchmark::timestamp();
        for (usize i = 0; i < iterations; ++i) {
            const auto result = call();
            if (!valid(result))
                return failed(name, "loop", result);
        }
        const auto end = benchmark::timestamp();
        return end > start && cpu() == 0 && report(name, end - start);
    }
};

bool run() {
    const auto id = invoke(Call::self);
    const auto tp = detail::address(__builtin_thread_pointer());
    auto time = invoke(Call::clock);
    if (id <= 0 || !tp || time < 0)
        return false;
    Series series;
    if (!series.measure("timer", timer_only) ||
        !series.measure(
            "self", [] { return invoke(Call::self); }, [id](i64 v) { return v == id; }) ||
        !series.measure("core", [] { return invoke(Call::core); }) ||
        !series.measure(
            "clock", [] { return invoke(Call::clock); },
            [&](i64 now) {
                if (now < time)
                    return false;
                time = now;
                return true;
            }) ||
        !series.measure(
            "tls", [] { return invoke(Call::get_thread_pointer); },
            [tp](i64 v) { return u64(v) == tp; }) ||
        !series.measure("set_tls", [tp] { return invoke(Call::set_thread_pointer, tp); }) ||
        !series.measure(
            "affinity", [] { return invoke(Call::affinity, 0, 0); },
            [](i64 v) { return v == 1; }) ||
        set_thread_pointer(~u64{}) != Status::invalid || thread_pointer() != tp ||
        u64(invoke(Call::get_thread_pointer)) != tp)
        return false;

    if (!series.measure(
            "view_self", [] { return thread_id(); }, [id](i64 v) { return v == id; }) ||
        !series.measure("view_core", [] { return cpu(); }) ||
        !series.measure(
            "view_affinity", [] { return affinity(); }, [](i64 v) { return v == 1; }) ||
        !series.measure(
            "view_clock", [] { return clock_ms(); },
            [&](i64 now) {
                if (now < time)
                    return false;
                time = now;
                return true;
            }) ||
        invoke(Call::clock) < time)
        return false;

    auto rings = current_rings();
    const auto empty = [&] {
        const auto *cq = rings.completions;
        const auto *sq = rings.submissions;
        return __atomic_load_n(&cq->tail, __ATOMIC_ACQUIRE) == sq->consumed &&
               __atomic_load_n(&cq->submitted, __ATOMIC_ACQUIRE) == sq->tail;
    };
    if (!empty() || !series.measure("enter", [] { return invoke(Call::enter); }) ||
        !series.measure(
            "poll", [] { return invoke(Call::enter, 1, 0); },
            [](i64 v) { return v == i32(Status::timeout); }) ||
        !empty())
        return false;

    const auto port = service(Slot::echo);
    u64 attributes{}, range{};
    abi::Statistics stats{};
    const auto cpus = cpu_count();
    if (!series.measure(
            "describe",
            [&] {
                return detail::invoke_registers(Call::describe_handle, port.value, attributes,
                                                range);
            },
            [&](i64 v) {
                return v == u32(Object::port) && u32(attributes) == u32(Rights::send) && !range;
            }) ||
        !series.measure(
            "stats", [&] { return invoke(Call::stats, detail::address(&stats)); },
            [&](i64 v) { return !v && stats.cpus && stats.cpus == cpus && stats.threads; }))
        return false;

    u32 word = 0;
    const auto va = detail::address(&word);
    if (!series.measure("wake", [va] { return invoke(Call::wake_word, va, 1); }) ||
        !series.measure(
            "wait_mismatch", [va] { return invoke(Call::wait_word, va, 1, 1); },
            [](i64 v) { return v == i32(Status::conflict); }))
        return false;

    auto page = Mapping::allocate(1);
    if (!page)
        return false;
    auto *byte = page->data<volatile u8>();
    *byte = 42;
    bool writable = true;
    if (!series.measure("protect",
                        [&] {
                            writable = !writable;
                            const auto access = writable ? Access::read_write : Access::read;
                            return invoke(Call::protect, page->address(), page_size, u32(access));
                        }) ||
        !writable || *byte != 42)
        return false;
    *byte = 7;
    return *byte == 7 && series.measure("yield", [] { return invoke(Call::yield); });
}

bool pinned(const benchmark::Affinity &previous) {
    if (!previous || set_affinity(1) != Status::ok)
        return false;

    ScopeExit restore{[&] { (void)previous.apply(); }};

    return cpu() == 0 && affinity() == 1 && run();
}
} // namespace

int app_main(const abi::Startup &startup) {
    if (equal(startup.args, "threadlife") || equal(startup.args, "thread_remote"))
        return benchmark::threadlife::measure(equal(startup.args, "thread_remote"));
    if (equal(startup.args, "base"))
        return benchmark::bases::run();
    const benchmark::Affinity original;
    if (!pinned(original) || !original.current()) {
        line("SYSBENCH FAIL");
        return 1;
    }
    line("SYSBENCH PASS");
    return 0;
}
