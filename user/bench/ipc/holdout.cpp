#include "bench/affinity.hpp"
#include "bench/array.hpp"
#include "bench/layout.hpp"
#include "holdout_trace.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <initializer_list>
#include <new>

namespace {
using namespace holdout;
using namespace services;

static_assert(abi::depth >= 16);
constexpr u64 timeout_ms = 8000;
constexpr u32 cancelled = 1u << 31;

using benchmark::pinned;

bool pin(u32 core) {
    return pin_cpu(core) == Status::ok && pinned(core);
}

u32 load(const u32 &word) {
    return __atomic_load_n(&word, __ATOMIC_ACQUIRE);
}

struct Population {
    u64 processes, threads, handles, objects, outstanding, frames;
    bool operator==(const Population &) const = default;
};

// The shell checks frame recovery again after the command itself exits.
[[gnu::noinline]] Population population(bool frames) {
    const auto s = statistics();
    return {s.processes,      s.threads,   s.handles,
            s.memory_objects, s.in_flight, frames ? s.free_pages : 0};
}

struct alignas(64) Lane {
    Counts replies;
    u32 early{}, busy{};
    u64 ticks{};
};

struct Trial {
    Trace trace;
    u32 ready{}, start{}, done{}, quiet{}, release{};
    u32 failed{};
    char reason[40]{};
    alignas(64) u32 finished{};
    benchmark::Column<Lane> lanes{};
    benchmark::Column<u64> samples{};

    bool fail(const char *stage) {
        if (__atomic_exchange_n(&failed, 1, __ATOMIC_RELAXED))
            return false;
        copy_string(reason, sizeof(reason), stage);
        for (auto *word : {&ready, &start, &done, &quiet, &release})
            if (!(__atomic_fetch_or(word, cancelled, __ATOMIC_RELEASE) & cancelled))
                wake_word(*word, ~usize{});
        return false;
    }

    bool arrive(u32 &word, u32 target = 1) {
        const auto count = __atomic_add_fetch(&word, 1, __ATOMIC_ACQ_REL);
        return count < target || (count == target && wake_word(word, ~usize{}) >= 0);
    }

    bool wait(u32 &word, u32 target = 1) const {
        const auto deadline = Deadline::after(timeout_ms);
        for (;;) {
            const auto seen = load(word);
            if (seen >= target)
                return seen == target;
            const auto left = deadline.remaining();
            if (!left)
                return false;
            const auto rc = wait_word(word, seen, left);
            if (rc != Status::ok && rc != Status::conflict && rc != Status::timeout)
                return false;
        }
    }

    bool enter() { return arrive(ready, 2 * trace.lanes()) && wait(start); }

    Result<u64> spawn() const {
        // A collected child can still have a pending supervisor record.
        const auto limit = Deadline::after(timeout_ms);
        for (;;) {
            auto pid = fork_process();
            if (pid != std::unexpected(Status::limit) || load(failed) || !limit.remaining())
                return pid;
            yield();
        }
    }

    void reap(u64 pid) {
        const auto status = wait_process(pid);
        if (!status || status->code || status->vector != -1)
            fail("child exit");
    }
};

struct Client {
    Handle common, local;
    u32 lane;
    EventLoop loop{};

    bool exchange(Batch batch, u32 turn, u32 &busy) {
        const auto deadline = Deadline::after(timeout_ms);
        const auto prefix = (u64(environment().pid) << 32) | (turn << 16);
        u32 pending = (1u << batch.width) - 1;
        Ticket tickets[abi::depth];
        for (u32 attempt = 0; pending; ++attempt) {
            if (attempt == 4096 || !deadline.remaining())
                return false;
            const auto base = prefix | (attempt << 4);
            for (auto slots = pending; slots; slots &= slots - 1) {
                const auto slot = __builtin_ctz(slots);
                const auto cookie = base + slot;
                const u32 route = batch.shared & (1u << slot) ? 0 : lane + 1;
                Message payload{1, 0, {cookie, ~cookie, route, lane}, {}};
                auto ticket = loop.post(route ? local : common, cookie, payload);
                if (!ticket)
                    return false;
                tickets[slot] = *ticket;
            }
            // A busy completion consumes its own credit. Complete the entire
            // attempt before assigning a fresh ticket to any rejected slot.
            u32 waiting = pending;
            while (waiting) {
                Event event;
                if (loop.wait_until(event, deadline) != Status::ok)
                    return false;
                const auto slot = event.cookie - base;
                if (slot >= batch.width || !(waiting & (1u << slot)) ||
                    event.ticket() != tickets[slot] || event.badge || event.source || event.memory)
                    return false;
                const auto bit = 1u << slot;
                waiting &= ~bit;
                if (event.status == Status::busy) {
                    ++busy;
                    continue;
                }
                const auto &msg = event.message;
                if (event.status != Status::ok || msg.op != 2 || msg.length ||
                    msg.args[0] != event.cookie || msg.args[1] != ~event.cookie ||
                    msg.args[2] != ((batch.shared & bit) ? 0 : lane + 1) || msg.args[3] != lane)
                    return false;
                pending &= ~bit;
            }
        }
        Event extra;
        return !loop.try_pop(extra);
    }

    bool run(Trial &team) {
        const auto core = team.trace.client(lane);
        const auto turns = team.trace.turns();
        auto *times = team.samples.data() + lane * turns;
        auto &out = team.lanes[lane];
        Batch work[longest];
        if (!pin(core))
            return false;
        out = {};
        for (u32 i = 0; i < turns; ++i) {
            times[i] = 0;
            work[i] = team.trace.batch(lane, i);
        }
        u32 warmup{};
        if (!exchange({2, 1}, 0, warmup) || !team.enter())
            return false;
        const auto begin = benchmark::timestamp();
        for (u32 i = 0; i < turns; ++i) {
            const auto start = benchmark::timestamp();
            if (!exchange(work[i], i + 1, out.busy))
                return false;
            const auto end = benchmark::timestamp();
            if (end <= start || !pinned(core))
                return false;
            times[i] = end - start;
            out.replies.add(work[i]);
            if (!load(team.finished))
                out.early = out.replies.completed;
        }
        const auto end = benchmark::timestamp();
        __atomic_store_n(&team.finished, 1, __ATOMIC_RELEASE);
        out.ticks = end - begin;
        return end > begin && team.arrive(team.done, team.trace.lanes()) && team.wait(team.release);
    }
};

// Route zero belongs to the controller. Each private listener accepts
// requests from exactly one child. Both use the same reply loop.
[[gnu::noinline]] bool serve(u32 route, u64 child, u32 count) {
    EventLoop loop;
    Event event;
    const auto deadline = Deadline::after(timeout_ms);
    for (u32 i = 0; i < count; ++i) {
        if (loop.wait_until(event, deadline) != Status::ok || !event.token() ||
            event.kind != Kind::request || event.status != Status::ok || event.badge ||
            !event.origin || event.cookie || event.memory || !event.source ||
            (route && event.source != child))
            return false;
        auto &msg = event.message;
        if (msg.op != 1 || msg.length || msg.args[0] >> 32 != u32(event.source) ||
            msg.args[1] != ~msg.args[0] || msg.args[2] != route ||
            (route && msg.args[3] + 1 != route))
            return false;
        msg.op = 2;
        if (loop.post_reply(event.token(), Status::ok, msg) != Status::ok)
            return false;
    }
    return loop.flush() == Status::ok && !loop.try_pop(event);
}

bool pair(Trial &team, Handle common, u32 lane) {
    const auto core = team.trace.server(lane);
    auto port = create_channel();
    if (!port || !pin(core))
        return team.fail("private endpoint");
    auto pid = team.spawn();
    if (!pid)
        return team.fail("fork client");
    if (!*pid) {
        Client client{common, port->get(), lane};
        const bool ok = client.run(team);
        if (!ok)
            team.fail("client");
        exit_process(ok ? 0 : 1);
    }
    ScopeExit collect{[&] {
        port->reset();
        team.reap(*pid);
    }};
    const auto plan = team.trace.offered(lane);
    const auto route = lane + 1;
    return (serve(route, *pid, 1) && team.enter() &&
            serve(route, *pid, plan.completed - plan.shared) && pinned(core) &&
            team.arrive(team.quiet, team.trace.lanes()) && team.wait(team.release)) ||
           team.fail("private replies");
}

bool run(Trial &team, u64 &elapsed) {
    const auto count = team.trace.lanes();
    benchmark::Array<u64> children(count);
    u64 shared{};
    auto common = create_channel();
    if (!children || !common)
        return false;
    ScopeExit collect{[&] {
        common->reset();
        for (auto pid : children)
            if (pid)
                team.reap(pid);
    }};
    for (u32 i = 0; i < count; ++i) {
        shared += team.trace.offered(i).shared;
        auto pid = team.spawn();
        if (!pid)
            return team.fail("fork listener");
        if (!*pid)
            exit_process(pair(team, common->get(), i) ? 0 : 1);
        children[i] = *pid;
    }
    if (!serve(0, 0, count) || !team.wait(team.ready, 2 * count))
        return team.fail("warmup");
    const auto before = population(true);
    const auto start = benchmark::timestamp();
    if (!team.arrive(team.start) || !serve(0, 0, shared) || !team.wait(team.done, count))
        return team.fail("shared replies");
    const auto end = benchmark::timestamp();
    elapsed = end - start;
    if (end <= start || !pinned(0) || !team.wait(team.quiet, count) || population(true) != before ||
        !team.arrive(team.release))
        return team.fail("quiescence");
    return true;
}

struct Field {
    const char *name;
    u64 value;
};

bool format(auto &text, const char *name, std::initializer_list<Field> fields) {
    text.append(name);
    for (const auto &item : fields)
        text.append(' ').append(item.name).append('=').decimal(item.value);
    text.append('\n');
    return !text.truncated();
}

constexpr u64 scale = 1000000, billion = 1000000000;

bool report(Trial &team, u64 elapsed, Text<448> &summary) {
    const auto &trace = team.trace;
    u64 least = scale, slow = ~u64{}, fast{}, worst{};
    u32 completed{}, shared{}, busy{};
    for (u32 i = 0; i < trace.lanes(); ++i) {
        const auto &lane = team.lanes[i];
        if (lane.replies != trace.offered(i) || !lane.ticks || lane.ticks > elapsed)
            return false;
        auto *times = team.samples.data() + i * trace.turns();
        const auto rank = benchmark::percentiles(times, trace.turns());
        const auto rate = lane.replies.completed * billion / lane.ticks;
        if (!rate)
            return false;
        least = min(least, lane.early * scale / lane.replies.completed);
        fast = max(fast, rate);
        slow = min(slow, rate);
        worst = max(worst, rank.p99);
        completed += lane.replies.completed;
        shared += lane.replies.shared;
        busy += lane.busy;
        Text<248> row;
        if (!format(row, "HOLDOUT LANE",
                    {{"lane", i},
                     {"client", trace.client(i)},
                     {"server", trace.server(i)},
                     {"completed", lane.replies.completed},
                     {"shared", lane.replies.shared},
                     {"busy", lane.busy},
                     {"early", lane.early},
                     {"ticks", lane.ticks},
                     {"p99", rank.p99},
                     {"max_tsc", times[trace.turns() - 1]}}) ||
            print(row.c_str()) != Status::ok)
            return false;
    }
    if (!fast || !elapsed)
        return false;
    const auto samples = trace.lanes() * trace.turns();
    const auto rank = benchmark::percentiles(team.samples.data(), samples);
    return format(summary, "HOLDOUT PASS",
                  {{"cpus", trace.cpus},
                   {"profile", trace.profile},
                   {"lanes", trace.lanes()},
                   {"turns", trace.turns()},
                   {"completed", completed},
                   {"shared", shared},
                   {"busy", busy},
                   {"early_ppm", least},
                   {"fairness_ppm", slow * scale / fast},
                   {"elapsed_tsc", elapsed},
                   {"rpc_per_gtsc", completed * billion / elapsed},
                   {"p50", rank.p50},
                   {"p95", rank.p95},
                   {"p99", rank.p99},
                   {"worst_lane_p99", worst},
                   {"max_tsc", team.samples[samples - 1]}});
}

bool exercise(Trace trace, Text<448> &summary) {
    benchmark::Layout layout{sizeof(Trial)};
    const auto lanes = layout.reserve<Lane>(trace.lanes());
    const auto samples = layout.reserve<u64>(trace.lanes() * trace.turns());
    auto region = create_memory(layout.pages());
    if (!region)
        return false;
    auto mapping = Mapping::map(region->get(), true);
    if (!mapping)
        return false;
    region->reset();
    auto &team = *::new (mapping->data()) Trial{trace};
    lanes.bind(&team, team.lanes);
    samples.bind(&team, team.samples);
    u64 elapsed{};
    if (!run(team, elapsed) || (load(team.ready) & cancelled)) {
        if (load(team.ready) & cancelled)
            line(Text<80>{}.append("holdout stage=").append(team.reason).c_str());
        return false;
    }
    return report(team, elapsed, summary) && mapping->unmap() == Status::ok;
}
} // namespace

int app_main(const abi::Startup &startup) {
    const auto cpus = cpu_count();
    const benchmark::Affinity mask;
    const auto name = startup.args[0];
    if (cpus < 2 || name < 'a' || name > 'f' || startup.args[1] || !mask || !pin(0))
        return 1;
    ScopeExit restore{[&] { (void)mask.apply(); }};
    Text<448> summary;
    const auto initial = population(false);
    if (!exercise({u32(name - 'a' + 1), cpus}, summary) || population(false) != initial) {
        line("HOLDOUT FAIL");
        return 1;
    }
    return print(summary.c_str()) == Status::ok ? 0 : 1;
}
