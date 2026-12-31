#include "bench/affinity.hpp"
#include "measure.hpp"
#include "client/console.hpp"
#include <xc/thread.hpp>

namespace {
using namespace services;
constexpr unsigned samples = 512;
constexpr unsigned batch = 64;

// A plain inline thread-pointer read can be folded into a loop invariant.
// Use the same opaque call boundary for the empty and getter controls.
[[gnu::noinline]] u64 control(u64 value) {
    asm volatile("" : "+r"(value)::"memory");
    return value;
}

[[gnu::noinline]] u64 pointer() {
    auto value = thread_pointer();
    asm volatile("" : "+r"(value)::"memory");
    return value;
}

class Series {
    u64 ticks_[samples];
    u64 elapsed_{};
    Text<512> row_;

  public:
    explicit Series(unsigned cpus) {
        row_.append("TLS PASS cpus=")
            .decimal(cpus)
            .append(" samples=")
            .decimal(samples)
            .append(" batch=")
            .decimal(batch);
    }

    template <class Op> bool run(const char *name, Op read, u64 expected) {
        for (unsigned i = 0; i <= samples; ++i) {
            const auto start = benchmark::timestamp();
            for (unsigned j = 0; j < batch; ++j) {
                // Prevent hoisting an invariant SQ or CQ load out of the loop.
                asm volatile("" ::: "memory");
                if (read() != expected)
                    return false;
            }
            const auto end = benchmark::timestamp();
            if (end <= start || cpu() != 0)
                return false;
            if (i) {
                ticks_[i - 1] = end - start;
                elapsed_ += end - start;
            }
        }
        const auto p = benchmark::percentiles(ticks_, samples);
        row_.append(" ")
            .append(name)
            .append("_p50=")
            .decimal(p.p50)
            .append(" ")
            .append(name)
            .append("_p95=")
            .decimal(p.p95)
            .append(" ")
            .append(name)
            .append("_p99=")
            .decimal(p.p99);
        return true;
    }

    bool report() {
        row_.append(" elapsed_tsc=").decimal(elapsed_).append('\n');
        return !row_.truncated() && print(row_.c_str()) == Status::ok;
    }
};

bool exercise() {
    const benchmark::Affinity mask;
    if (!mask || set_affinity(1) != Status::ok)
        return false;
    ScopeExit restore{[&] { (void)mask.apply(); }};
    const auto tp = detail::invoke(abi::Call::get_thread_pointer);
    const auto id = detail::invoke(abi::Call::self);
    const auto rings = current_rings();
    if (tp <= 0 || id <= 0 || !rings.submissions || !rings.completions || cpu())
        return false;
    Series series{cpu_count()};
    return series.run(
               "empty", [tp] { return control(tp); }, tp) &&
           series.run("get", pointer, tp) &&
           series.run(
               "cq", [] { return detail::address(current_rings().completions); },
               detail::address(rings.completions)) &&
           series.run("id", [] { return thread_id(); }, id) && series.report();
}
} // namespace

int app_main(const xc::abi::Startup &) {
    if (exercise())
        return 0;
    line("TLS FAIL");
    return 1;
}
