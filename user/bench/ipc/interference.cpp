#include "bench/array.hpp"
#include "bench/layout.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;
constexpr u32 width = abi::depth, batches = 512;
constexpr u64 timeout_ms = 8000;
static_assert(width == 16);

u32 observe(const u32 &word) {
    return __atomic_load_n(&word, __ATOMIC_ACQUIRE);
}

bool pinned(u32 core) {
    return cpu() == core && affinity() == (1ull << core);
}

bool pin(u32 core) {
    return set_affinity(1ull << core) == Status::ok && pinned(core);
}

struct alignas(64) Lane {
    u64 elapsed{};
    u32 joins{}, overlap{};
};

struct Trial {
    u32 cpus, pairs;
    bool active;
    u32 failed{};
    char reason[40]{};
    alignas(64) u32 ready{}, start{}, release{}, done{};
    alignas(64) u32 joined{};
    benchmark::Column<Lane> lanes{};
    benchmark::Column<u64> times{};

    static constexpr u32 cancelled = 1u << 31;

    bool fail(const char *stage) {
        u32 empty = 0;
        if (__atomic_compare_exchange_n(&failed, &empty, 1u, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            copy_string(reason, sizeof(reason), stage);
            for (auto *gate : {&ready, &start, &release}) {
                __atomic_fetch_or(gate, cancelled, __ATOMIC_RELEASE);
                wake_word(*gate, ~usize{});
            }
        }
        return false;
    }

    const char *diagnostic() const { return (observe(ready) & cancelled) ? reason : "aborted"; }

    bool wait(u32 &word, u32 expected = 1) {
        const auto limit = clock_ms() + timeout_ms;
        for (;;) {
            const auto value = observe(word);
            if (value & cancelled)
                return false;
            if (value == expected)
                return true;
            const auto now = clock_ms();
            if (now >= limit)
                return fail("barrier timeout");
            const auto status = wait_word(word, value, limit - now);
            if (status != Status::ok && status != Status::conflict && status != Status::timeout)
                return fail("barrier");
        }
    }

    bool signal(u32 &word, u32 expected = 1) {
        const auto old = __atomic_fetch_add(&word, 1, __ATOMIC_ACQ_REL);
        if (old & cancelled)
            return false;
        if (old >= expected)
            return fail("excess arrival");
        return old + 1 != expected || wake_word(word, ~usize{}) >= 0 || fail("wake");
    }

    void reap(u64 pid) {
        const auto child = wait_process(pid);
        if (!child || child->code || child->vector != -1)
            fail("child exit");
    }

    bool retire(u64 &previous, u32 &count) {
        auto worker = [](void *arg) -> i32 {
            return pinned(*static_cast<u32 *>(arg)) ? i32(thread_id()) : 0;
        };
        u32 target = cpus < 4 ? 0 : 1;
        Thread thread;
        if (thread.start(worker, &target, 1ull << target) != Status::ok)
            return fail("worker start");
        const auto tid = thread.id();
        const auto status = thread.join();
        if (!status || u32(*status) != u32(tid) || tid == previous || !pinned(0))
            return fail("worker join");
        previous = tid;
        __atomic_store_n(&joined, ++count, __ATOMIC_RELEASE);
        return true;
    }

    bool measure(u64 &elapsed) {
        if (!wait(ready, pairs))
            return false;
        const auto deadline = clock_ms() + timeout_ms;
        u64 previous{};
        u32 count{};
        const auto begin = benchmark::timestamp();
        if (!signal(start))
            return false;
        // Only RPC lanes write done. Their CPUs are disjoint from this
        // controller even when each side has just one CPU.
        do {
            if (observe(failed))
                return false;
            if (clock_ms() >= deadline)
                return fail("client timeout");
            if (active) {
                if (!retire(previous, count))
                    return false;
            } else {
                asm volatile("pause" ::: "memory");
            }
        } while (observe(done) != pairs);
        const auto end = benchmark::timestamp();
        if (end <= begin || !pinned(0))
            return fail("controller clock");
        elapsed = end - begin;
        return signal(release);
    }
};

struct Pair {
    Trial &trial;
    u32 index;
    u64 client;
    Handle port;
    EventLoop loop{};

    template <bool serving> bool exchange(u32 batch) {
        const auto base = (u64(client) << 32) | (batch * width);
        Ticket first{};
        if constexpr (!serving) {
            for (u32 i = 0; i < width; ++i) {
                const auto cookie = base + i;
                Message msg{1, 0, {cookie, ~cookie}, {}};
                const auto posted = loop.post(port, cookie, msg);
                if (!posted)
                    return trial.fail("submission");
                if (!i)
                    first = *posted;
            }
        }
        u32 seen{};
        Event event;
        for (u32 i = 0; i < width; ++i) {
            if (loop.wait(event, timeout_ms) != Status::ok || event.status != Status::ok ||
                event.badge || event.memory)
                return trial.fail("delivery");
            const auto &msg = event.message;
            const auto cookie = msg.args[0];
            const auto slot = cookie - base;
            if (slot >= width || (seen & (1u << slot)) || msg.op != 1 || msg.length ||
                msg.args[1] != ~cookie)
                return trial.fail("payload");
            seen |= 1u << slot;
            if constexpr (serving) {
                if (event.kind != Kind::request || event.source != client || !event.origin ||
                    !event.token() || event.cookie ||
                    loop.post_reply(event.token(), Status::ok, msg) != Status::ok)
                    return trial.fail("reply");
            } else if (event.kind != Kind::response || event.source ||
                       event.ticket() != Ticket{first.sequence + slot, first.origin} ||
                       event.cookie != cookie)
                return trial.fail("response");
        }
        return !loop.try_pop(event) || trial.fail("extra event");
    }

    bool serve(u32 core) {
        for (u32 batch = 0; batch <= batches; ++batch)
            if (observe(trial.failed) || !exchange<true>(batch))
                return false;
        Event event;
        if (loop.flush() != Status::ok || loop.try_pop(event) || !pinned(core))
            return trial.fail("server completion");
        return trial.wait(trial.release);
    }

    bool run(u32 core) {
        if (!pin(core))
            return trial.fail("client affinity");
        auto &lane = trial.lanes[index];
        auto *samples = trial.times.data() + index * batches;
        memset(samples, 0, batches * sizeof(*samples));
        // A successful warmup proves that the server is already serving.
        if (!exchange<false>(0) || !trial.signal(trial.ready, trial.pairs) ||
            !trial.wait(trial.start))
            return false;
        const auto initial = observe(trial.joined);
        u32 prior = initial, first{};
        const auto start = benchmark::timestamp();
        for (u32 i = 0; i < batches; ++i) {
            const auto begin = benchmark::timestamp();
            if (!exchange<false>(i + 1))
                return false;
            const auto end = benchmark::timestamp();
            if (end <= begin || !pinned(core))
                return trial.fail("client clock");
            samples[i] = end - begin;
            const auto value = observe(trial.joined);
            if (value != prior) {
                // Exclude both boundary batches. No cross-CPU TSC subtraction.
                if (!first)
                    first = i + 1;
                else
                    lane.overlap = i - first;
                prior = value;
            }
        }
        const auto stop = benchmark::timestamp();
        if (stop <= start)
            return trial.fail("lane clock");
        lane.elapsed = stop - start;
        lane.joins = prior - initial;
        __atomic_fetch_add(&trial.done, 1, __ATOMIC_RELEASE);
        return trial.wait(trial.release);
    }
};

bool pair(Trial &trial, u32 index) {
    const auto server = trial.cpus < 4 ? trial.cpus - 1 : 3 + 2 * index;
    if (!pin(server))
        return trial.fail("server affinity");
    auto listener = create_channel();
    if (!listener)
        return trial.fail("port");
    const auto pid = fork_process();
    if (!pid)
        return trial.fail("client fork");
    if (!*pid) {
        Pair sender{trial, index, environment().pid, listener->get()};
        exit_process(sender.run(trial.cpus == 2 ? server : server - 1) ? 0 : 1);
    }
    ScopeExit reap{[&] {
        listener->reset();
        trial.reap(*pid);
    }};
    Pair receiver{trial, index, *pid, listener->get()};
    return receiver.serve(server);
}

bool run(Trial &trial, u64 &elapsed) {
    benchmark::Array<u64> children(trial.pairs);
    if (!children)
        return trial.fail("children");
    ScopeExit reap{[&] {
        for (auto pid : children)
            if (pid)
                trial.reap(pid);
    }};
    for (u32 i = 0; i < trial.pairs; ++i) {
        auto child = fork_process();
        if (!child)
            return trial.fail("server fork");
        if (!*child)
            exit_process(pair(trial, i) ? 0 : 1);
        children[i] = *child;
    }
    return trial.measure(elapsed);
}
} // namespace

int app_main(const abi::Startup &startup) {
    const auto cpus = cpu_count();
    const auto mask = affinity();
    const auto solo = equal(startup.args, "solo");
    if (!mask || cpus < 2 || cpus > abi::max_cpus || (!solo && *startup.args) || !pin(0)) {
        line("INTERFERENCE FAIL stage=configuration");
        return 1;
    }
    ScopeExit restore{[&] { (void)set_affinity(mask); }};
    const auto pairs = cpus < 4 ? 1u : (cpus - 2) / 2;
    benchmark::Layout layout{sizeof(Trial)};
    const auto lanes = layout.reserve<Lane>(pairs);
    const auto times = layout.reserve<u64>(pairs * batches);
    auto region = create_memory(layout.pages());
    if (!region) {
        line("INTERFERENCE FAIL stage=memory");
        return 1;
    }
    auto mapping = Mapping::map(region->get(), true);
    if (!mapping) {
        line("INTERFERENCE FAIL stage=mapping");
        return 1;
    }
    region->reset();
    auto &trial = *::new (mapping->data()) Trial{cpus, pairs, !solo};
    lanes.bind(&trial, trial.lanes);
    times.bind(&trial, trial.times);
    u32 finished{};
    Thread watchdog;
    auto expire = [](void *arg) -> i32 {
        auto &word = *static_cast<u32 *>(arg);
        (void)wait_word(word, 0, 3 * timeout_ms);
        if (!observe(word))
            exit_process(125);
        return 0;
    };
    if (watchdog.start(expire, &finished) != Status::ok) {
        line("INTERFERENCE FAIL stage=watchdog");
        return 1;
    }
    ScopeExit finish{[&] {
        __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
        wake_word(finished);
    }};

    Text<400> text;
    u64 elapsed{};
    if (!run(trial, elapsed) || observe(trial.failed)) {
        line(text.append("INTERFERENCE FAIL stage=").append(trial.diagnostic()).c_str());
        return 1;
    }
    const auto samples = pairs * batches;
    const auto completed = samples * width;
    const auto rank = benchmark::percentiles(trial.times.data(), samples);
    const auto joins = observe(trial.joined);
    u64 slowest{};
    u32 least = batches, observed = joins, overlap{};
    for (u32 i = 0; i < pairs; ++i) {
        const auto &lane = trial.lanes[i];
        slowest = max(slowest, lane.elapsed);
        observed = min(observed, lane.joins);
        least = min(least, lane.overlap);
        overlap += lane.overlap;
    }
    text.append("INTERFERENCE PASS cpus=")
        .decimal(cpus)
        .append(" churn=")
        .decimal(!solo)
        .append(" pairs=")
        .decimal(pairs)
        .append(" batch=")
        .decimal(width)
        .append(" samples=")
        .decimal(samples)
        .append(" completed=")
        .decimal(completed)
        .append(" joins=")
        .decimal(joins)
        .append(" min_joins=")
        .decimal(observed)
        .append(" overlap=")
        .decimal(overlap)
        .append(" min_overlap=")
        .decimal(least)
        .append(" slowest_tsc=")
        .decimal(slowest)
        .append(" elapsed_tsc=")
        .decimal(elapsed)
        .append(" rpc_per_gtsc=")
        .decimal(completed * 1000000000ull / elapsed)
        .append(" p50=")
        .decimal(rank.p50)
        .append(" p95=")
        .decimal(rank.p95)
        .append(" p99=")
        .decimal(rank.p99)
        .append(" max_tsc=")
        .decimal(trial.times[samples - 1])
        .append('\n');
    return !text.truncated() && print(text.c_str()) == Status::ok ? 0 : 1;
}
