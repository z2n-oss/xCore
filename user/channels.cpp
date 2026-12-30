#include "measure.hpp"
#include "protocol.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;
constexpr u32 width = abi::depth, batches = 256;
constexpr u64 watchdog_ms = 10000;
static_assert(width == 16 && abi::max_cpus <= 15);

// The first two batches test admission before the clock starts. Hold every
// server until all endpoints have a full batch of outstanding reply credits.
enum Phase : unsigned { queued, answered, ready, start, done, release, phases };
enum class Mode { local, cross, cancel };

struct Team {
    static constexpr u32 cancelled = 1u << 31;
    u32 cpus;
    u32 flags[phases]{};
    u32 failed{};
    char reason[48]{};
    alignas(64) u64 times[abi::max_cpus * batches]{};

    u32 all() const { return (1u << cpus) - 1; }

    bool stopped() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }

    const char *diagnostic() const {
        // The winning reporter publishes its text before cancelling the gates.
        return (__atomic_load_n(&flags[queued], __ATOMIC_ACQUIRE) & cancelled) ? reason : "aborted";
    }

    bool fail(const char *stage) {
        u32 empty = 0;
        if (__atomic_compare_exchange_n(&failed, &empty, environment().pid, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            copy_string(reason, sizeof(reason), stage);
            for (auto &word : flags) {
                __atomic_fetch_or(&word, cancelled, __ATOMIC_RELEASE);
                wake_word(word, ~usize{});
            }
        }
        return false;
    }

    u32 target(Phase phase) const {
        if (phase == start || phase == release)
            return 1;
        if (phase == ready)
            return all() | (all() << abi::max_cpus);
        return all();
    }

    bool signal(Phase phase, u32 bit = 1) {
        auto &word = flags[phase];
        const auto before = __atomic_fetch_or(&word, bit, __ATOMIC_ACQ_REL);
        if (before & cancelled)
            return false;
        if (before & bit)
            return fail("duplicate arrival");
        return (before | bit) != target(phase) || wake_word(word, ~usize{}) >= 0 || fail("wake");
    }

    bool wait(Phase phase) {
        auto &word = flags[phase];
        const auto deadline = clock_ms() + watchdog_ms;
        for (;;) {
            const auto seen = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
            if (seen & cancelled)
                return false;
            if (seen == target(phase))
                return true;
            const auto now = clock_ms();
            if (now >= deadline)
                return fail("barrier timeout");
            const auto status = wait_word(word, seen, deadline - now);
            if (status != Status::ok && status != Status::conflict && status != Status::timeout)
                return fail("barrier");
        }
    }

    void reap(u32 pid) {
        const auto child = wait_process(pid);
        if (!child || child->code || child->vector != -1)
            fail("child exit");
    }

    Result<u32> spawn() const {
        // A collected child can still have an exit record awaiting init.
        const auto deadline = clock_ms() + watchdog_ms;
        for (;;) {
            auto child = fork_process();
            if (child != std::unexpected(Status::limit) || stopped() || clock_ms() >= deadline)
                return child;
            yield();
        }
    }
};

bool pinned(u32 core) {
    return cpu() == core && affinity() == (1ull << core);
}

struct Channel {
    Team &team;
    u32 id, server, client;
    Handle port;
    EventLoop loop{};

    u64 base(u32 batch) const { return (u64(client) << 32) | (batch * width); }

    Message payload(u64 cookie, u32 sender) const {
        auto m = message(Op::ping);
        m.args[0] = cookie;
        m.args[1] = ~cookie;
        m.args[2] = id;
        m.args[3] = sender;
        return m;
    }

    bool submit(u32 batch) {
        for (u32 slot = 0; slot < width; ++slot) {
            const auto cookie = base(batch) + slot;
            if (loop.post(port, cookie, payload(cookie, client)) != Status::ok)
                return team.fail("submission");
        }
        return true;
    }

    bool receive(Event &event) {
        // A failed peer can be asleep in a different process's event loop.
        // Poll for cancellation only on timeout, outside normal delivery.
        for (u64 waited = 0; waited < watchdog_ms; waited += 250) {
            const auto status = loop.wait(event, 250);
            if (status == Status::ok)
                return true;
            if (status != Status::timeout)
                return team.fail(describe(status));
            if (team.stopped())
                return false;
        }
        return team.fail("IPC timeout");
    }

    template <bool requests>
    bool check(const Event &event, u32 batch, u32 &seen, Status status = Status::ok) const {
        if (event.status != status || event.memory || event.badge || event.reserved)
            return team.fail("event metadata");
        if constexpr (requests) {
            if (event.kind != Kind::request || !event.token || event.cookie ||
                event.source != client)
                return team.fail("request identity");
        } else if (event.kind != Kind::response || event.source || event.token) {
            return team.fail("response identity");
        }
        const auto &m = event.message;
        const auto cookie = requests ? m.args[0] : event.cookie;
        const auto slot = cookie - base(batch);
        if (slot >= width || (seen & (1u << slot)))
            return team.fail("cookie");
        seen |= 1u << slot;
        if (status == Status::ok &&
            (m.op != u32(Op::ping) || m.length || m.args[0] != cookie || m.args[1] != ~cookie ||
             m.args[2] != id || m.args[3] != (requests ? client : server)))
            return team.fail("payload");
        return true;
    }

    template <bool requests> bool drain(u32 batch) {
        u64 tokens[width];
        u32 seen = 0;
        Event event;
        for (u32 i = 0; i < width; ++i) {
            if (!(i ? loop.try_pop(event) : receive(event)))
                return team.fail("partial batch");
            if (!check<requests>(event, batch, seen))
                return false;
            if constexpr (requests)
                tokens[event.message.args[0] - base(batch)] = event.token;
        }
        if (loop.try_pop(event))
            return team.fail("extra event");
        if constexpr (requests) {
            // Reverse the replies to exercise token routing independently
            // of the original submission order.
            for (u32 i = width; i; --i)
                if (loop.post_reply(tokens[i - 1], Status::ok,
                                    payload(base(batch) + i - 1, server)) != Status::ok)
                    return team.fail("reply");
        }
        return true;
    }

    bool flush_replies() {
        Event event;
        return (loop.flush() == Status::ok && !loop.try_pop(event)) || team.fail("rejected reply");
    }

    bool connect() {
        const auto info = inspect(port);
        if (!info || info->resource.kind != Object::port || info->rights != Rights::send ||
            info->badge || client == server)
            return team.fail("inherited endpoint");
        if (set_affinity(1ull << id) != Status::ok || !pinned(id))
            return team.fail("client affinity");
        return true;
    }

    bool run_client() {
        // Each fork inherits the shared area with demand-mapped translations.
        // Touch this client's entire sample slice before the start barrier.
        auto *samples = team.times + id * batches;
        memset(samples, 0, batches * sizeof(*samples));
        // The full local SQ rejects an extra post. After the first flush,
        // the second full SQ remains queued until the client returns credits.
        if (!submit(0) || loop.post(port, 0, {}) != Status::busy || loop.flush() != Status::ok ||
            !submit(1) || loop.flush() != Status::busy || loop.post(port, 0, {}) != Status::busy)
            return team.fail("credit pressure");
        if (!team.signal(queued, 1u << id) || !team.wait(answered) || !drain<false>(0) ||
            !drain<false>(1) || !team.signal(ready, 1u << id) || !team.wait(start))
            return false;
        for (u32 batch = 0; batch < batches; ++batch) {
            if (team.stopped())
                return false;
            const auto begin = benchmark::timestamp();
            if (!submit(batch + 2) || !drain<false>(batch + 2))
                return false;
            const auto end = benchmark::timestamp();
            if (end <= begin || !pinned(id))
                return team.fail("client timer");
            samples[batch] = end - begin;
        }
        return team.signal(done, 1u << id) && team.wait(release);
    }

    bool run_server(u32 core) {
        if (!team.wait(queued) || !drain<true>(0) || loop.post_reply(0) != Status::busy ||
            !flush_replies() || !team.signal(answered, 1u << id))
            return team.fail("server warmup");
        if (!drain<true>(1) || !flush_replies() ||
            !team.signal(ready, 1u << (id + abi::max_cpus)) || !team.wait(start))
            return false;
        // Waiting for the next request submits the previous reply batch.
        for (u32 batch = 0; batch < batches; ++batch)
            if (team.stopped() || !drain<true>(batch + 2))
                return false;
        if (!flush_replies() || !pinned(core))
            return team.fail("server completion");
        return team.wait(release);
    }

    bool cancel_client() {
        if (!submit(0) || loop.flush() != Status::ok || !team.signal(queued))
            return team.fail("cancel submission");
        u32 seen = 0;
        Event event;
        for (u32 i = 1; i < width; ++i)
            if (!receive(event) || !check<false>(event, 0, seen, Status::cancelled))
                return false;
        // The main thread waits for these cancellations before replying.
        if (loop.try_pop(event) || !team.signal(answered))
            return team.fail("early completion");
        return receive(event) && check<false>(event, 0, seen) &&
               (!loop.try_pop(event) || team.fail("duplicate completion"));
    }

    bool cancel_server() {
        if (!team.wait(queued))
            return false;

        struct Accepted {
            const Channel *channel;
            u64 cookie{}, token{};
        } accepted{this};

        auto consume = [](void *arg) -> i32 {
            auto &item = *static_cast<Accepted *>(arg);
            // Only this thread enters the endpoint. Leave the other requests
            // unread in its own CQ and pass the consumed token to the main thread.
            const auto rings = current_rings();
            EventLoop receiver(rings);
            Event event;
            u32 seen = 0;
            if (!pinned(1) || receiver.wait(event, watchdog_ms) != Status::ok ||
                !item.channel->check<true>(event, 0, seen))
                return 1;
            const auto tail = __atomic_load_n(&rings.completions->tail, __ATOMIC_ACQUIRE);
            if (tail - rings.submissions->consumed != width - 1)
                return 1;
            item.cookie = event.message.args[0];
            __atomic_store_n(&item.token, event.token, __ATOMIC_RELEASE);
            return 0;
        };
        Thread worker;
        if (worker.start(consume, &accepted, 1ull << 1) != Status::ok)
            return team.fail("receiver start");
        const auto joined = worker.join();
        if (!joined || *joined)
            return team.fail("receiver exit");
        const auto token = __atomic_load_n(&accepted.token, __ATOMIC_ACQUIRE);
        if (!token || !team.wait(answered))
            return team.fail("unread cancellation");
        return (reply(token, Status::ok, payload(accepted.cookie, server)) == Status::ok &&
                reply(token) == Status::denied) ||
               team.fail("transferred token");
    }
};

bool pair(Team &team, u32 id, Mode mode) {
    const auto core = mode == Mode::cross ? (id + 1) % team.cpus : id;
    if (set_affinity(1ull << core) != Status::ok || !pinned(core))
        return team.fail("server affinity");
    auto listener = create_channel();
    if (!listener)
        return team.fail("anonymous endpoint");
    const auto server = environment().pid;
    const auto child = team.spawn();
    if (!child)
        return team.fail("fork client");
    Channel channel{team, id, server, *child ? *child : environment().pid, listener->get()};
    if (!*child)
        return channel.connect() &&
               (mode == Mode::cancel ? channel.cancel_client() : channel.run_client());
    ScopeExit reap{[&] { team.reap(*child); }};
    return mode == Mode::cancel ? channel.cancel_server() : channel.run_server(core);
}

bool run(Team &team, Mode mode, u64 &elapsed) {
    u32 children[abi::max_cpus]{};
    ScopeExit reap{[&] {
        for (auto pid : children)
            if (pid)
                team.reap(pid);
    }};
    for (u32 id = 0; id < team.cpus; ++id) {
        if (team.stopped())
            return false;
        const auto pid = team.spawn();
        if (!pid)
            return team.fail("fork server");
        if (!*pid)
            exit_process(pair(team, id, mode) ? 0 : 1);
        children[id] = *pid;
    }
    if (mode == Mode::cancel)
        return true;
    const auto original = affinity();
    if (!original || set_affinity(1) != Status::ok)
        return team.fail("timer affinity");
    ScopeExit restore{[&] {
        if (set_affinity(original) != Status::ok)
            team.fail("restore affinity");
    }};
    if (!team.wait(ready) || !pinned(0))
        return team.fail("coordinator");
    const auto begin = benchmark::timestamp();
    if (!team.signal(start) || !team.wait(done))
        return false;
    const auto end = benchmark::timestamp();
    if (end <= begin || !pinned(0))
        return team.fail("elapsed time");
    elapsed = end - begin;
    return team.signal(release);
}
} // namespace

int app_main(const abi::Startup &startup) {
    const auto cpus = statistics().cpus;
    const auto cross = equal(startup.args, "cross");
    const auto cancel = equal(startup.args, "cancel");
    if ((startup.args[0] && !cross && !cancel) || cpus < 2 || cpus > abi::max_cpus) {
        line("CHANNELS FAIL stage=configuration");
        return 1;
    }
    auto memory = create_memory(align_up(sizeof(Team)) / page_size);
    if (!memory) {
        line("CHANNELS FAIL stage=memory");
        return 1;
    }
    auto mapping = Mapping::map(memory->get(), true);
    if (!mapping) {
        line("CHANNELS FAIL stage=share");
        return 1;
    }
    memory->reset();
    auto &team = *::new (mapping->data()) Team{cancel ? 1u : cpus};
    u64 elapsed{};
    Text<256> out;
    const auto mode = cancel ? Mode::cancel : cross ? Mode::cross : Mode::local;
    if (!run(team, mode, elapsed) || team.stopped()) {
        line(out.append(cancel ? "CHANNELS CANCEL FAIL stage=" : "CHANNELS FAIL stage=")
                 .append(team.diagnostic())
                 .append(" pid=")
                 .decimal(team.failed)
                 .c_str());
        return 1;
    }
    if (cancel) {
        line("CHANNELS CANCEL PASS replied=1 cancelled=15");
        return 0;
    }
    const auto samples = cpus * batches;
    const auto completed = samples * width;
    const auto rank = benchmark::percentiles(team.times, samples);
    out.append("CHANNELS PASS cpus=")
        .decimal(cpus)
        .append(" cross=")
        .decimal(cross)
        .append(" pairs=")
        .decimal(cpus)
        .append(" batch=")
        .decimal(width)
        .append(" samples=")
        .decimal(samples)
        .append(" completed=")
        .decimal(completed)
        .append(" busy=")
        .decimal(__builtin_popcount(team.flags[queued]))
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
        .append('\n');
    return !out.truncated() && print(out.c_str()) == Status::ok ? 0 : 1;
}
