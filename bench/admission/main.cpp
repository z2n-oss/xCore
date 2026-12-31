#include "model.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <memory>
#include <sched.h>
#include <string_view>
#include <thread>
#include <unistd.h>

namespace {
using namespace admission;
using Clock = std::chrono::steady_clock;
using Count = std::uint64_t;
constexpr unsigned batch = 64, capacity = 32768, period = 16;

[[noreturn]] void fail(const char *why) {
    std::fprintf(stderr, "admission bench failed: %s\n", why);
    std::exit(1);
}

unsigned number(std::string_view text, unsigned limit) {
    unsigned value{};
    auto end = text.data() + text.size();
    auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value > limit)
        fail("invalid number");
    return value;
}

struct Config {
    std::string_view layout, pattern;
    unsigned lanes, writers, ms, attempts, pauses;
    std::array<int, cpus> map{};

    Config(int argc, char **argv)
        : layout(argv[1]), pattern(argv[2]), lanes(number(argv[3], cpus)),
          writers(number(argv[4], lanes)), ms(number(argv[5], 60000)),
          attempts(argc > 6 ? number(argv[6], 4096) : 32),
          pauses(argc > 7 ? number(argv[7], 65536) : 128) {
        if (!ms || !lanes || (pattern == "delay" && (!writers || writers >= lanes || !attempts)))
            fail("invalid duration, lanes or delayed-owner configuration");
        if (pattern != "match" && pattern != "disjoint" && pattern != "extend" &&
            pattern != "delay")
            fail("unknown pattern");
        map.fill(-1);
        if (argc < 9)
            return;
        cpu_set_t available;
        if (sched_getaffinity(0, sizeof(available), &available))
            fail("getaffinity");
        std::string_view input(argv[8]);
        for (unsigned i = 0; i < lanes; ++i) {
            const auto sep = input.find(',');
            if ((sep == input.npos) != (i + 1 == lanes))
                fail("wrong number of CPU IDs");
            const auto id = number(input.substr(0, sep), CPU_SETSIZE - 1);
            if (!CPU_ISSET(id, &available))
                fail("duplicate or unavailable CPU");
            CPU_CLR(id, &available);
            map[i] = int(id);
            if (sep != input.npos)
                input.remove_prefix(sep + 1);
        }
    }

    void pin(unsigned i) const {
        if (map[i] < 0)
            return;
        cpu_set_t target;
        CPU_ZERO(&target);
        CPU_SET(map[i], &target);
        if (sched_setaffinity(0, sizeof(target), &target))
            fail("setaffinity");
    }
};

Count ns(Clock::duration duration) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}

struct alignas(64) Result {
    Count start{}, end{}, batches{}, in_window{}, denied{}, rejected{}, fallback{};
    Count queued{}, drained{}, delayed{}, longest{}, sum{};
    std::array<Count, capacity> samples;

    void record(Count elapsed) {
        longest = std::max(longest, elapsed);
        if (!(batches % period))
            samples[(batches / period) % capacity] = elapsed;
        ++batches;
    }

    void print(const Config &c, unsigned i, size_t bytes, Count elapsed) {
        const auto count = std::min<Count>(capacity, (batches + period - 1) / period);
        std::sort(samples.begin(), samples.begin() + count);
        const auto p = [&](unsigned rank) {
            return count ? samples[(rank * count + 99) / 100 - 1] : 0;
        };
        std::cout << c.layout << ',' << c.pattern << ',' << c.lanes << ',' << c.writers << ','
                  << c.ms << ',' << c.attempts << ',' << c.pauses << ',' << i << ',' << c.map[i]
                  << ',' << (i < c.writers ? "writer" : "reader") << ',' << bytes << ',' << elapsed
                  << ',' << start << ',' << end << ',' << batches * batch << ','
                  << in_window * batch << ',' << denied << ',' << rejected << ',' << fallback << ','
                  << queued << ',' << drained << ',' << delayed << ',' << count << ',' << p(50)
                  << ',' << p(99) << ',' << longest << '\n';
    }
};

struct alignas(64) Process {
    Count version{1};
};

template <Layout layout> int run(const Config &c) {
    using D = Domain<layout>;
    D domain;
    Process processes[slots]{};
    auto results = std::make_unique<Result[]>(c.lanes);
    std::latch ready(c.lanes);
    std::atomic<Clock::time_point> start{};
    std::array<std::jthread, cpus> workers;
    for (unsigned i = 0; i < c.lanes; ++i)
        workers[i] = std::jthread([&, i] {
            c.pin(i);
            const bool writer = i < c.writers;
            const bool delayed = c.pattern == "delay" && i == c.writers;
            const bool extend = c.pattern == "extend";
            const auto a = (c.pattern == "match" || delayed) ? 0 : (extend && writer ? 15 : i);
            const auto b = extend ? 31 : 31 - a;
            const auto both = slot(a) | slot(b);
            auto &source = processes[a];
            auto &target = processes[b];
            auto &out = results[i];
            const auto observe = [&](Access access) {
                if (delayed && access == Access::borrowed) {
                    ++out.delayed;
                    for (unsigned n = 0; n < c.pauses; ++n)
                        kernel::arch::relax();
                }
                if (!extend && source.version != target.version)
                    fail("partial pair publication");
                out.sum += source.version + target.version;
            };

            ready.count_down();
            start.wait({}, std::memory_order_relaxed);
            const auto epoch = start.load(std::memory_order_acquire);
            const auto end = epoch + std::chrono::milliseconds(c.ms);
            auto last = Clock::now();
            out.start = ns(last - epoch);
            while (last < end) {
                for (unsigned n = 0; n < batch; ++n) {
                    bool queued = false, drained = false;
                    const auto stalled = [&](Delay d) {
                        (d == Delay::ticket ? queued : drained) = true;
                    };
                    if (writer) {
                        typename D::Writer exclusive(domain, both, stalled);
                        ++source.version;
                        ++target.version;
                    } else {
                        const auto attempt =
                            read(domain, i, extend ? slot(a) : both, extend ? slot(b) : 0,
                                 c.attempts, observe, stalled);
                        out.denied += attempt.denied;
                        out.rejected += attempt.rejected;
                        out.fallback += attempt.fallback;
                    }
                    out.queued += queued;
                    out.drained += drained;
                }
                const auto current = Clock::now();
                out.record(ns(current - last));
                out.in_window += current <= end;
                last = current;
            }
            out.end = ns(last - epoch);
        });
    ready.wait();
    start.store(Clock::now(), std::memory_order_release);
    start.notify_all();
    Count elapsed{}, updates{};
    bool stalled = false;
    for (unsigned i = 0; i < c.lanes; ++i) {
        workers[i].join();
        const auto &out = results[i];
        elapsed = std::max(elapsed, out.end);
        stalled |= !out.in_window;
        if (i < c.writers)
            updates += out.batches * batch;
        else if (out.batches && !out.sum)
            fail("missing payload");
    }
    Count changed = 0;
    for (auto &p : processes)
        changed += p.version - 1;
    if (changed != 2 * updates)
        fail("lost writer updates");
    std::cout << "layout,pattern,lanes,writers,ms,attempts,pauses,lane,host_cpu,role,bytes,"
                 "elapsed_ns,start_ns,end_ns,completed,in_window,denied,rejected,fallback,queued,"
                 "drained,delayed,samples,p50_64_ns,p99_64_ns,max_64_ns\n";
    for (unsigned i = 0; i < c.lanes; ++i)
        results[i].print(c, i, sizeof(domain), elapsed);
    if (stalled)
        std::fprintf(stderr, "at least one lane completed no full batch inside the window\n");
    return stalled ? 2 : 0;
}
} // namespace

int main(int argc, char **argv) {
    if (argc == 1) {
        admission::verify(2048);
        return 0;
    }
    if (argc < 6 || argc > 9)
        fail("usage: admission-bench global|mask|rows match|disjoint|extend|delay "
             "lanes writers ms [attempts [pauses [cpu-list]]]");
    const Config config(argc, argv);
    alarm(config.ms / 1000 + 60);
    if (config.layout == "global")
        return run<Layout::global>(config);
    if (config.layout == "mask")
        return run<Layout::mask>(config);
    if (config.layout == "rows")
        return run<Layout::rows>(config);
    fail("unknown layout");
}
