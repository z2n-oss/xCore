#include "measure.hpp"
#include "protocol.hpp"
#include <xc/thread.hpp>
#include <utility>

namespace {
using namespace services;
constexpr u32 batches = 128, width = abi::depth, yields = 2048, wakes = 256;
constexpr u32 group = 16, yield_groups = yields / group;
constexpr u32 attempts = 4096;
constexpr u64 watchdog_ms = 10000;
static_assert(width == 16 && width * attempts == 1u << 16);

// Prefault once, then give each CPU a contiguous slice of each series.
// No sample counters, allocations or cross-CPU TSC differences are needed.
struct Samples {
    alignas(64) u64 ipc[abi::max_cpus * batches];
    alignas(64) u64 yielding[abi::max_cpus * yield_groups];
    alignas(64) u64 waking[abi::max_cpus * wakes];
};

Samples samples;
static_assert(batches % 8 == 0 && yield_groups % 8 == 0 && wakes % 8 == 0);

// In-place heapsort keeps the freestanding report's stack usage constant.
bool percentiles(const char *name, u64 *data, u32 count) {
    auto sift = [&](u32 i, u32 end) {
        const auto value = data[i];
        while (i * 2 + 1 < end) {
            auto child = i * 2 + 1;
            if (child + 1 < end && data[child] < data[child + 1])
                ++child;
            if (data[child] <= value)
                break;
            data[i] = data[child];
            i = child;
        }
        data[i] = value;
    };
    for (u32 i = count / 2; i; --i)
        sift(i - 1, count);
    for (u32 end = count - 1; end; --end) {
        std::swap(data[0], data[end]);
        sift(0, end);
    }
    const auto rank = [&](u32 p) { return data[(count * p + 99) / 100 - 1]; };
    Text<144> output;
    output.append("contend op=")
        .append(name)
        .append(" n=")
        .decimal(count)
        .append(" p50=")
        .decimal(rank(50))
        .append(" p95=")
        .decimal(rank(95))
        .append(" p99=")
        .decimal(rank(99))
        .append('\n');
    return !output.truncated() && print(output.c_str()) == Status::ok;
}

struct Team;

struct alignas(64) Worker {
    Team *team{};
    u32 id{}, turn{}, busy{};
    Rings rings{};
};

struct Team {
    static constexpr u32 stop = 1u << 31;
    u32 count;
    Worker workers[abi::max_cpus]{};
    u32 arrived{}, phase{};
    const char *error{};
    u32 failed_cpu{};
    u64 start{}, elapsed[3]{};

    bool stopped() const { return __atomic_load_n(&error, __ATOMIC_ACQUIRE); }

    bool fail(const char *stage) {
        const char *empty = nullptr;
        if (__atomic_compare_exchange_n(&error, &empty, stage, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            failed_cpu = cpu();
            auto cancel = [&](u32 &word) {
                __atomic_fetch_or(&word, stop, __ATOMIC_RELEASE);
                wake_word(word, count);
            };
            cancel(arrived);
            cancel(phase);
            for (u32 i = 0; i < count; ++i)
                cancel(workers[i].turn);
        }
        return false;
    }

    bool wait(u32 &word, u32 target) {
        for (;;) {
            const auto seen = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
            if (seen & stop)
                return false;
            if (seen >= target)
                return true;
            const auto rc = wait_word(word, seen, watchdog_ms);
            if (rc != Status::ok && rc != Status::conflict &&
                seen == __atomic_load_n(&word, __ATOMIC_ACQUIRE))
                return fail(describe(rc));
        }
    }

    // Each secondary worker announces exactly once per phase and then
    // sleeps. CPU 0 measures the interval from release to the last arrival.
    bool meet(u32 id, u32 step) {
        if (cpu() != id || affinity() != (1ull << id))
            return fail("affinity");
        const auto target = step * (count - 1);
        if (id) {
            if (__atomic_add_fetch(&arrived, 1, __ATOMIC_ACQ_REL) == target &&
                wake_word(arrived) < 0)
                return fail("arrival");
            return wait(phase, step);
        }
        if (!wait(arrived, target))
            return false;
        if (step == 1) {
            for (u32 i = 1; i < count; ++i)
                for (u32 j = 0; j < i; ++j)
                    if (workers[i].rings.submissions == workers[j].rings.submissions ||
                        workers[i].rings.completions == workers[j].rings.completions)
                        return fail("shared rings");
        } else {
            const auto end = benchmark::timestamp();
            if (end <= start)
                return fail("timer");
            elapsed[step - 2] = end - start;
        }
        start = benchmark::timestamp();
        __atomic_fetch_add(&phase, 1, __ATOMIC_RELEASE);
        return wake_word(phase, count - 1) >= 0 || fail("release");
    }
};

bool ping(Worker &self, EventLoop &loop, u32 batch) {
    auto &team = *self.team;
    const auto port = service(echo);
    const auto prefix = (u64(thread_id()) << 32) | (batch << 16);
    const auto deadline = clock_ms() + watchdog_ms;
    auto ping = message(Op::ping);
    ping.args[2] = batch;
    ping.args[3] = self.id;
    u32 pending = (1u << width) - 1;
    for (u32 attempt = 0; pending; ++attempt) {
        if (team.stopped())
            return false;
        if (attempt == attempts || clock_ms() >= deadline)
            return team.fail("backpressure");
        const u64 base = prefix | (attempt * width);
        for (auto slots = pending; slots; slots &= slots - 1) {
            const auto cookie = base + __builtin_ctz(slots);
            ping.args[0] = cookie;
            ping.args[1] = ~cookie;
            if (loop.post(port, cookie, ping) != Status::ok)
                return team.fail("submission ring");
        }
        // Drain every attempt before reusing its credits. A busy item keeps
        // its slot in the logical batch and gets a fresh cookie on retry.
        u32 outstanding = pending;
        while (outstanding) {
            const auto now = clock_ms();
            if (now >= deadline)
                return team.fail("reply timeout");
            Event event;
            const auto status = loop.wait(event, deadline - now);
            if (status != Status::ok)
                return team.fail(describe(status));
            const auto slot = event.cookie - base;
            if (slot >= width || !(outstanding & (1u << slot)) || event.kind != Kind::response ||
                event.token || event.memory)
                return team.fail("completion");
            outstanding &= ~(1u << slot);
            if (event.status == Status::busy) {
                ++self.busy;
                continue;
            }
            const auto &out = event.message;
            if (event.status != Status::ok || out.op != ping.op || out.length ||
                out.args[0] != event.cookie || out.args[1] != ~event.cookie ||
                out.args[2] != batch || out.args[3] != self.id)
                return team.fail("echo payload");
            pending &= ~(1u << slot);
        }
        if (pending)
            yield();
    }
    return true;
}

template <u32 count> bool measure(Worker &self, u64 *values, auto operation) {
    auto *local = values + self.id * count;
    for (u32 i = 0; i < count; ++i) {
        if (self.team->stopped())
            return false;
        const auto begin = benchmark::timestamp();
        if (!operation(i))
            return false;
        const auto end = benchmark::timestamp();
        if (end <= begin)
            return self.team->fail("sample timer");
        local[i] = end - begin;
    }
    return true;
}

bool handoffs(Worker &self) {
    auto &team = *self.team;
    // Adjacent pairs have independent wait addresses. With an odd CPU
    // count the final group passes the token around three CPUs.
    const bool triple = (team.count & 1) && self.id >= team.count - 3;
    const u32 first = triple ? team.count - 3 : self.id & ~1u;
    const auto next = self.id + 1 == first + (triple ? 3u : 2u) ? first : self.id + 1;
    auto &peer = team.workers[next].turn;
    // The leader starts each round and waits for the token to return.
    // A relay waits for the token and passes it to the next participant.
    return measure<wakes>(self, samples.waking, [&](u32 i) {
        if (self.id != first && !team.wait(self.turn, i + 1))
            return false;
        __atomic_fetch_add(&peer, 1, __ATOMIC_RELEASE);
        if (wake_word(peer) < 0)
            return team.fail("handoff");
        return self.id != first || team.wait(self.turn, i + 1);
    });
}

bool exercise(Worker &self) {
    auto &team = *self.team;
    self.rings = current_rings();
    EventLoop loop(self.rings);
    if (!ping(self, loop, batches) || !team.meet(self.id, 1))
        return false;
    self.busy = 0;
    if (!measure<batches>(self, samples.ipc, [&](u32 i) { return ping(self, loop, i); }))
        return false;
    Event extra;
    if (loop.try_pop(extra))
        return team.fail("extra reply");
    auto yield_group = [](u32) {
        for (u32 i = 0; i < group; ++i)
            yield();
        return true;
    };
    return team.meet(self.id, 2) && measure<yield_groups>(self, samples.yielding, yield_group) &&
           team.meet(self.id, 3) && handoffs(self) && team.meet(self.id, 4);
}

i32 run(void *argument) {
    return exercise(*static_cast<Worker *>(argument)) ? 0 : 1;
}

i32 failure(void *argument) {
    auto &team = *static_cast<Team *>(argument);
    Text<128> text;
    line(text.append("CONTEND FAIL cpu=")
             .decimal(team.failed_cpu)
             .append(" stage=")
             .append(team.error)
             .c_str());
    return 1;
}
} // namespace

int app_main(const abi::Startup &) {
    const auto cpus = statistics().cpus;
    const auto original = affinity();
    if (cpus < 2 || cpus > abi::max_cpus || !original || set_affinity(1) != Status::ok) {
        line("CONTEND FAIL stage=setup");
        return 1;
    }
    ScopeExit restore{[&] { (void)set_affinity(original); }};
    memset(&samples, 0, sizeof(samples));
    Team team{cpus};
    Thread threads[abi::max_cpus];
    for (u32 i = 0; i < cpus; ++i) {
        auto &worker = team.workers[i];
        worker.team = &team;
        worker.id = i;
        if (i && threads[i].start(run, &worker, 1ull << i) != Status::ok) {
            team.fail("start");
            break;
        }
    }
    if (!team.stopped() && !exercise(team.workers[0]))
        team.fail("main");
    for (u32 i = 1; i < cpus && threads[i].id(); ++i) {
        const auto result = threads[i].join();
        if (!result || *result)
            team.fail("join");
    }
    if (team.stopped()) {
        // A failed batch can leave CPU 0 with pending replies. Report the
        // error on fresh rings, joined by the thread owner on scope exit.
        Thread reporter;
        if (reporter.start(failure, &team, 1) != Status::ok)
            failure(&team);
        return 1;
    }
    if (!percentiles("ipc", samples.ipc, cpus * batches) ||
        !percentiles("yield16", samples.yielding, cpus * yield_groups) ||
        !percentiles("wake", samples.waking, cpus * wakes))
        return 1;
    u64 busy = 0;
    for (u32 i = 0; i < cpus; ++i)
        busy += team.workers[i].busy;
    const auto &[ipc, scheduling, waking] = team.elapsed;
    Text<256> output;
    output.append("CONTEND PASS cpus=")
        .decimal(cpus)
        .append(" batch=")
        .decimal(width)
        .append(" echo=")
        .decimal(batches * width * cpus)
        .append(" busy=")
        .decimal(busy)
        .append(" ipc_tsc=")
        .decimal(ipc)
        .append(" yields=")
        .decimal(yields * cpus)
        .append(" yield_tsc=")
        .decimal(scheduling)
        .append(" wakes=")
        .decimal(wakes * cpus)
        .append(" wake_tsc=")
        .decimal(waking)
        .append(" elapsed_tsc=")
        .decimal(ipc + scheduling + waking)
        .append('\n');
    return !output.truncated() && print(output.c_str()) == Status::ok ? 0 : 1;
}
