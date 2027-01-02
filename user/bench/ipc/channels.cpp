#include "bench/affinity.hpp"
#include "bench/array.hpp"
#include "bench/layout.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include "protocol/echo.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;
constexpr u32 width = abi::depth, batches = 256;
constexpr u64 watchdog_ms = 10000;
static_assert(width == 16);

// The first two batches test admission before the clock starts. Hold every
// server until all endpoints have a full batch of outstanding reply credits.
enum Phase : unsigned { queued, answered, ready, start, done, release, phases };
enum class Mode { local, cross, cancel };

struct Team {
    static constexpr u32 cancelled = 1u << 31;
    u32 cpus;
    bool grants{}, subjects{};
    u32 flags[phases]{};
    u64 failed{};
    char reason[48]{};
    benchmark::Column<u64> times{};
    Subject expected{};

    bool stopped() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }

    const char *diagnostic() const {
        // The winning reporter publishes its text before cancelling the gates.
        return (__atomic_load_n(&flags[queued], __ATOMIC_ACQUIRE) & cancelled) ? reason : "aborted";
    }

    bool fail(const char *stage) {
        u64 empty = 0;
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

    // Both roles arrive exactly once at ready. All other gates have
    // one publisher per channel or a single coordinator.
    u32 target(Phase phase) const {
        if (phase == start || phase == release)
            return 1;
        if (phase == ready)
            return 2 * cpus;
        return cpus;
    }

    bool signal(Phase phase) {
        auto &word = flags[phase];
        const auto before = __atomic_fetch_add(&word, 1, __ATOMIC_ACQ_REL);
        if (before & cancelled)
            return false;
        if (before >= target(phase))
            return fail("excess arrival");
        return before + 1 != target(phase) || wake_word(word, ~usize{}) >= 0 || fail("wake");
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

    void reap(u64 pid) {
        const auto child = wait_process(pid);
        if (!child || child->code || child->vector != -1)
            fail("child exit");
    }

    Result<u64> spawn() const {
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

using benchmark::pinned;

struct Channel {
    Team &team;
    u32 id;
    u64 server, client;
    Handle port;
    EventLoop loop{};
    UniqueHandle memory{};

    u64 base(u32 batch) const { return (u64(client) << 32) | (batch * width); }

    Message payload(u64 cookie, u64 sender) const {
        auto m = message(EchoOp::ping);
        m.args[0] = cookie;
        m.args[1] = ~cookie;
        m.args[2] = id;
        m.args[3] = sender;
        return m;
    }

    bool submit(u32 batch, u32 count = width) {
        for (u32 slot = 0; slot < count; ++slot) {
            const auto cookie = base(batch) + slot;
            if (!loop.post(port, cookie, payload(cookie, client), memory.get()))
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
        UniqueHandle grant{event.memory};
        if (event.status != status || bool(grant) != (requests && team.grants) || event.badge ||
            (requests ? !event.origin : event.origin != thread_id()))
            return team.fail("event metadata");
        if constexpr (requests) {
            if (event.kind != Kind::request || !event.token() || event.cookie ||
                event.source != client)
                return team.fail("request identity");
            if (team.subjects && request_subject(event.token()) != team.expected)
                return team.fail("request provenance");
        } else if (!event.ticket() || event.source) {
            return team.fail("response identity");
        }
        const auto &m = event.message;
        const auto cookie = requests ? m.args[0] : event.cookie;
        const auto slot = cookie - base(batch);
        if (slot >= width || (seen & (1u << slot)))
            return team.fail("cookie");
        seen |= 1u << slot;
        if (grant) {
            auto info = inspect(grant.get());
            if (!info || info->resource.kind != Object::region || info->rights != Rights::read)
                return team.fail("grant rights");
            if (!slot) {
                auto view = Mapping::map(grant.get());
                if (!view || view->size() != page_size ||
                    *view->data<u64>() != (u64(client) << 32 | id))
                    return team.fail("grant contents");
                if (batch < 2 && Mapping::map(grant.get(), true) != std::unexpected(Status::denied))
                    return team.fail("writable grant");
            }
        }
        if (status == Status::ok &&
            (m.op != u32(EchoOp::ping) || m.length || m.args[0] != cookie || m.args[1] != ~cookie ||
             m.args[2] != id || m.args[3] != (requests ? client : server)))
            return team.fail("payload");
        return true;
    }

    template <bool requests> bool drain(u32 batch) {
        ReplyToken tokens[width];
        u32 seen = 0;
        Event event;
        for (u32 i = 0; i < width; ++i) {
            // A service can receive the first grant immediately with
            // the remaining requests still waiting in its mailbox.
            if (!i || (requests && team.grants)) {
                if (!receive(event))
                    return false;
            } else if (!loop.try_pop(event)) {
                return team.fail("partial batch");
            }
            if (!check<requests>(event, batch, seen))
                return false;
            if constexpr (requests)
                tokens[event.message.args[0] - base(batch)] = event.token();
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
        if (pin_cpu(id) != Status::ok || !pinned(id))
            return team.fail("client affinity");
        return true;
    }

    bool prepare() {
        if (team.grants) {
            auto object = create_memory(1);
            if (!object)
                return team.fail("grant allocation");
            auto view = Mapping::map(object->get(), true);
            if (!view)
                return team.fail("grant mapping");
            *view->data<u64>() = (u64(client) << 32) | id;
            memory = static_cast<UniqueHandle &&>(*object);
        }
        return true;
    }

    bool run_client() {
        if (!prepare())
            return false;
        // Each fork inherits the shared area with demand-mapped translations.
        // Touch this client's entire sample slice before the start barrier.
        auto *samples = team.times.data() + id * batches;
        memset(samples, 0, batches * sizeof(*samples));
        // The full local SQ rejects an extra post. After the first flush,
        // the second full SQ remains queued until the client returns credits.
        if (!submit(0) || loop.post(port, 0, {}) != std::unexpected(Status::busy) ||
            loop.flush() != Status::ok || !submit(1) || loop.flush() != Status::busy ||
            loop.post(port, 0, {}) != std::unexpected(Status::busy))
            return team.fail("credit pressure");
        if (!team.signal(queued) || !team.wait(answered) || !drain<false>(0) || !drain<false>(1) ||
            !team.signal(ready) || !team.wait(start))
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
        return team.signal(done) && team.wait(release);
    }

    bool run_server(u32 core) {
        if (!team.wait(queued) || !drain<true>(0) || loop.post_reply({}) != Status::busy ||
            !flush_replies() || !team.signal(answered))
            return team.fail("server warmup");
        if (!drain<true>(1) || !flush_replies() || !team.signal(ready) || !team.wait(start))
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
            u64 cookie{};
            ReplyToken token{};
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
            item.token = event.token();
            return 0;
        };
        Thread worker;
        if (worker.start_on(consume, &accepted, 1) != Status::ok)
            return team.fail("receiver start");
        const auto joined = worker.join();
        if (!joined || *joined)
            return team.fail("receiver exit");
        const auto token = accepted.token;
        if (!token || !team.wait(answered))
            return team.fail("unread cancellation");
        return (reply(token, Status::ok, payload(accepted.cookie, server)) == Status::ok &&
                reply(token) == Status::denied) ||
               team.fail("transferred token");
    }
};

bool pair(Team &team, u32 id, Mode mode) {
    const auto core = mode == Mode::cross ? (id + 1) % team.cpus : id;
    if (pin_cpu(core) != Status::ok || !pinned(core))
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
    benchmark::Array<u64> children(team.cpus);
    if (!children)
        return team.fail("children");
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
    const benchmark::Affinity original;
    if (!original || set_affinity(1) != Status::ok)
        return team.fail("timer affinity");
    ScopeExit restore{[&] {
        if (original.apply() != Status::ok)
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

// One service on CPU 0 and one independent client on every other CPU.
// Every sender holds a batch of four grants until the server replies.
constexpr u32 fan_width = 4;

bool fan_client(Channel &c) {
    auto &team = c.team;
    auto *samples = team.times.data() + (c.id - 1) * batches;
    memset(samples, 0, batches * sizeof(*samples));
    const auto exchange = [&](u32 batch) {
        if (!c.submit(batch, fan_width))
            return false;
        u32 seen = 0;
        for (u32 i = 0; i < fan_width; ++i) {
            Event event;
            if (!c.receive(event) || !c.check<false>(event, batch, seen))
                return false;
        }
        return seen == (1u << fan_width) - 1 || team.fail("fan-in responses");
    };
    if (!c.connect() || !c.prepare() || !team.signal(queued) || !team.wait(queued) ||
        !exchange(0) || !team.signal(answered) || !team.wait(start))
        return false;
    for (u32 batch = 0; batch < batches; ++batch) {
        const auto begin = benchmark::timestamp();
        if (!exchange(batch + 1))
            return false;
        const auto end = benchmark::timestamp();
        if (end <= begin || !pinned(c.id))
            return team.fail("fan-in client timer");
        samples[batch] = end - begin;
    }
    return team.signal(done) && team.wait(release);
}

// Competing receivers own independent CQs. A client verifies every
// slot, even when one batch is split across workers. Only the controller
// times the interval. Timeouts let idle receivers notice the final barrier.
struct Receiver {
    Team *team;
    u64 *children;
    u32 core;
    u32 served{};
    Thread thread;

    bool run() {
        if (pin_cpu(core) != Status::ok)
            return team->fail("receiver affinity");
        Channel c{*team, 0, environment().pid, 0, {}};
        while (!team->stopped() && !__atomic_load_n(&team->flags[release], __ATOMIC_ACQUIRE)) {
            Event event;
            const auto rc = c.loop.wait(event, 10);
            if (rc == Status::timeout)
                continue;
            if (rc != Status::ok)
                return team->fail("receiver wait");
            const auto id = event.message.args[2];
            if (!id || id > team->cpus)
                return team->fail("receiver id");
            c.id = u32(id);
            c.client = children[id - 1];
            const auto cookie = event.message.args[0];
            u32 seen{};
            if (!c.check<true>(event, u32(cookie) / width, seen) ||
                c.loop.post_reply(event.token(), Status::ok, c.payload(cookie, c.server)) !=
                    Status::ok)
                return team->fail("receiver reply");
            ++served;
        }
        return !team->stopped() && pinned(core);
    }

    static i32 serve(void *arg) { return static_cast<Receiver *>(arg)->run() ? 0 : 1; }
};

bool receive_together(Team &team, u64 *children, u64 &elapsed) {
    benchmark::Array<Receiver> receivers(team.cpus);
    if (!receivers)
        return team.fail("receiver storage");
    for (u32 i = 0; i < team.cpus; ++i) {
        auto &r = receivers[i];
        r.team = &team;
        r.children = children;
        r.core = i;
        if (r.thread.start(Receiver::serve, &r) != Status::ok)
            return team.fail("start receiver");
    }
    if (!team.wait(answered))
        return false;
    const auto begin = benchmark::timestamp();
    if (!team.signal(start) || !team.wait(done))
        return false;
    const auto end = benchmark::timestamp();
    if (end <= begin || !pinned(0) || !team.signal(release))
        return team.fail("receiver controller");
    elapsed = end - begin;
    u64 count = 0;
    for (auto &r : receivers) {
        auto rc = r.thread.join();
        if (!rc || *rc)
            return team.fail("join receiver");
        count += r.served;
    }
    return count == u64(team.cpus) * (batches + 1) * fan_width || team.fail("receiver count");
}

bool fan_in(Team &team, u64 &elapsed, bool workers) {
    benchmark::Array<u64> children(team.cpus);
    benchmark::Array<u32> next(team.cpus);
    if (!children || !next)
        return team.fail("fan-in storage");
    auto listener = create_channel();
    const benchmark::Affinity original;
    if (!listener || !original || set_affinity(1) != Status::ok)
        return team.fail("fan-in server");
    const auto server = environment().pid;
    ScopeExit reap{[&] {
        for (auto pid : children)
            if (pid)
                team.reap(pid);
        if (original.apply() != Status::ok)
            team.fail("restore affinity");
    }};
    for (u32 i = 0; i < team.cpus; ++i) {
        auto pid = team.spawn();
        if (!pid)
            return team.fail("fan-in fork");
        if (!*pid) {
            Channel client{team, i + 1, server, environment().pid, listener->get()};
            exit_process(fan_client(client) ? 0 : 1);
        }
        children[i] = *pid;
    }
    if (workers)
        return receive_together(team, children.data(), elapsed);
    // The service must see each accepted prefix intact, even when a
    // single CQ drain contains requests from several independent clients.
    Channel service{team, 0, server, 0, listener->get()};
    const auto serve = [&] {
        ReplyToken tokens[fan_width];
        u32 seen = 0, batch = 0;
        for (u32 i = 0; i < fan_width; ++i) {
            Event event;
            if (!service.receive(event))
                return false;
            if (!i) {
                auto id = event.message.args[2];
                if (!id || id > team.cpus)
                    return team.fail("fan-in sender");
                service.id = u32(id);
                service.client = children[id - 1];
                batch = next[id - 1]++;
            }
            if (!service.check<true>(event, batch, seen))
                return false;
            tokens[i] = event.token();
        }
        if (seen != (1u << fan_width) - 1)
            return team.fail("fan-in requests");
        for (u32 i = fan_width; i; --i)
            if (service.loop.post_reply(tokens[i - 1], Status::ok,
                                        service.payload(service.base(batch) + i - 1, server)) !=
                Status::ok)
                return team.fail("fan-in reply");
        return service.loop.flush() == Status::ok || team.fail("fan-in flush");
    };
    for (u32 i = 0; i < team.cpus; ++i)
        if (!serve())
            return false;
    if (!team.wait(answered))
        return false;
    const auto begin = benchmark::timestamp();
    if (!team.signal(start))
        return false;
    for (u32 i = 0; i < team.cpus * batches; ++i)
        if (!serve())
            return false;
    if (!team.wait(done))
        return false;
    const auto end = benchmark::timestamp();
    if (end <= begin || !pinned(0))
        return team.fail("fan-in timer");
    elapsed = end - begin;
    return team.signal(release);
}

// Exercise each batch width once locally and once across CPUs, including
// both sides of the kernel's threshold for bulk request and reply handling.
constexpr u32 turns = 2 * width;

template <bool server> bool exchange(Channel &c, u32 cpus) {
    auto &team = c.team;
    Event event;
    if constexpr (server) {
        // No request can arrive before this wait expires. The client then
        // submits a request, times out and migrates before we can answer.
        if (c.loop.wait(event, 1) != Status::timeout || !team.signal(start) || !team.wait(queued))
            return team.fail("request timeout");
    } else if (!team.wait(start)) {
        return false;
    }
    ReplyToken stale{};
    for (u32 turn = 0; turn < turns; ++turn) {
        const auto count = 1 + (turn / 2 * 5) % width;
        // Hold the server on this CPU for both turns. The local replies
        // and the following cross-CPU requests share a single enter call.
        const bool remote = !server && (!turn || (turn & 1));
        const auto core = (turn / 2 + unsigned(remote)) % cpus;
        if (pin_cpu(core) != Status::ok || !pinned(core))
            return team.fail("migration");
        if constexpr (!server) {
            if (turn % 8 == 5)
                sleep_ms(1);
            for (u32 i = 0; i < count; ++i) {
                const auto cookie = c.base(turn) + i;
                if (!c.loop.post(c.port, cookie, c.payload(cookie, c.client)))
                    return team.fail("partial submission");
            }
            if (!turn && (c.loop.wait(event, 1) != Status::timeout ||
                          set_affinity(1) != Status::ok || !pinned(0) || !team.signal(queued)))
                return team.fail("reply timeout");
        }
        ReplyToken tokens[width];
        u32 seen = 0;
        for (u32 i = 0; i < count; ++i) {
            // Either side may win the race with the deadline. A timeout
            // leaves the request live, so never retransmit it.
            const auto status = c.loop.wait(event, 1);
            if (status != Status::ok && (status != Status::timeout || !c.receive(event)))
                return team.fail("event wait");
            const auto slot = server ? i : count - i - 1;
            if (!c.check<server>(event, turn, seen) || event.message.args[0] != c.base(turn) + slot)
                return team.fail("batch order");
            if constexpr (server)
                tokens[i] = event.token();
        }
        if constexpr (server) {
            if (stale && reply(stale) != Status::denied)
                return team.fail("stale token");
            stale = tokens[0];
            if (turn % 8 == 3)
                sleep_ms(1);
            for (u32 i = count; i; --i)
                if (c.loop.post_reply(tokens[i - 1], Status::ok,
                                      c.payload(c.base(turn) + i - 1, c.server)) != Status::ok)
                    return team.fail("partial reply");
            // The next timed wait submits these replies. After the final
            // turn the server waits for the first request of the close test.
        }
    }
    return true;
}

bool wait_for_disconnect(Channel &c) {
    const auto first = c.base(turns);
    if (!c.loop.post(c.port, first, c.payload(first, c.client)) || c.loop.flush() != Status::ok ||
        !c.team.wait(answered))
        return c.team.fail("accepted request");
    auto object = create_memory(1);
    if (!object)
        return c.team.fail("grant allocation");
    for (u32 i = 1; i < width; ++i)
        if (!c.loop.post(c.port, first + i, {}, object->get()))
            return c.team.fail("queued grant");
    if (c.loop.flush() != Status::ok)
        return c.team.fail("grant submission");
    object->reset();
    if (!c.team.signal(done))
        return false;
    Event event;
    u32 seen = 0;
    for (u32 i = 0; i < width; ++i)
        if (!c.receive(event) || !c.check<false>(event, turns, seen, Status::peer_closed))
            return false;
    // A replacement listener must never receive traffic from the old handle.
    seen = 0;
    return c.team.wait(release) && c.loop.post(c.port, c.base(turns + 1), {}) && c.receive(event) &&
           event.cookie == c.base(turns + 1) &&
           c.check<false>(event, turns + 1, seen, Status::peer_closed) && !c.loop.try_pop(event);
}

bool session(Team &team, UniqueHandle &listener, u32 cpus, bool abandon) {
    const auto server = environment().pid;
    const auto child = team.spawn();
    if (!child)
        return team.fail("stress fork");
    Channel c{team, 0, server, *child ? *child : environment().pid, listener.get()};
    if (!*child) {
        const bool ok =
            c.connect() && (abandon ? c.submit(0) && c.loop.flush() == Status::ok &&
                                          team.signal(ready) && team.wait(ready)
                                    : exchange<false>(c, cpus) && wait_for_disconnect(c));
        if (!ok)
            team.fail("stress client");
        exit_process(ok ? 0 : 1);
    }
    ScopeExit reap{[&] { team.reap(*child); }};
    Event event;
    if (!abandon) {
        u32 seen = 0;
        if (!exchange<true>(c, cpus) || !c.receive(event) || !c.check<true>(event, turns, seen) ||
            !team.signal(answered) || !team.wait(done))
            return team.fail("disconnect gate");
        // One consumed token and fifteen queued grants are still in flight.
        listener.reset();
        auto next = create_channel();
        if (!next || next->get() == c.port || reply(event.token()) != Status::denied)
            return team.fail("replace listener");
        listener.reset(next->release());
        return team.signal(release);
    }
    // Prepare replies in the SQ, then let the requester exit before entering
    // the kernel. Every rejected reply must retain its original token.
    const auto *sq = current_rings().submissions;
    const auto first = sq->tail;
    if (!c.drain<true>(0) || !team.signal(ready) || !team.wait(ready))
        return team.fail("abandon gate");
    team.reap(*child);
    reap.release();
    if (team.stopped() || c.loop.flush() != Status::ok)
        return team.fail("abandoned batch");
    for (u32 i = 0; i < width; ++i)
        if (!c.loop.try_pop(event) || event.kind != Kind::rejected_reply || event.memory ||
            event.cookie || !event.token() || event.status != Status::denied ||
            event.token() != sq->entries[(first + i) % width].token)
            return team.fail("abandoned token");
    return c.loop.wait(event, 0) == Status::timeout || team.fail("residual event");
}

bool stress_server(Team &team, u32 cpus) {
    // A prior exit record can still be released after wait_process.
    // Check for a deficit here and exact idle counts at the shell.
    auto before = statistics();
    for (u32 pass = 0; pass < 2; ++pass) {
        memset(team.flags, 0, sizeof(team.flags));
        auto listener = create_channel();
        if (!listener || !session(team, *listener, cpus, false) || team.stopped() ||
            !session(team, *listener, cpus, true))
            return team.fail("session");
        listener->reset();
        const auto deadline = clock_ms() + watchdog_ms;
        for (;;) {
            const auto after = statistics();
            if (after.processes == before.processes && after.threads == before.threads &&
                after.handles == before.handles && after.in_flight == before.in_flight &&
                after.memory_objects == before.memory_objects &&
                (!pass || after.free_pages >= before.free_pages)) {
                before = after; // Include lazy code and stack pages after warmup.
                break;
            }
            if (clock_ms() >= deadline)
                return team.fail("resource drift");
            sleep_ms(1);
        }
    }
    return true;
}

bool stress(Team &team, u32 cpus) {
    // Bound wait_process in a separate controller. Both endpoints must
    // remain single-threaded to exercise the CPU-local handoff.
    u32 finished{};
    Thread watchdog;
    auto expire = [](void *arg) -> i32 {
        auto &word = *static_cast<u32 *>(arg);
        (void)wait_word(word, 0, 2 * watchdog_ms);
        if (!__atomic_load_n(&word, __ATOMIC_ACQUIRE))
            exit_process(125);
        return 0;
    };
    if (watchdog.start(expire, &finished) != Status::ok)
        return team.fail("watchdog");
    ScopeExit finish{[&] {
        __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
        wake_word(finished);
    }};
    const auto server = team.spawn();
    if (!server)
        return team.fail("server fork");
    if (!*server)
        exit_process(stress_server(team, cpus) ? 0 : 1);
    team.reap(*server);
    return !team.stopped();
}
} // namespace

int app_main(const abi::Startup &startup) {
    const auto cpus = cpu_count();
    const auto shared = equal(startup.arguments(), "fanin grants");
    const auto workers = equal(startup.arguments(), "workers");
    const auto fan = workers || shared || equal(startup.arguments(), "fanin");
    const auto grants = shared || equal(startup.arguments(), "grants");
    const auto subjects = equal(startup.arguments(), "subjects");
    const auto cross = fan || grants || subjects || equal(startup.arguments(), "cross");
    const auto cancel = equal(startup.arguments(), "cancel");
    const auto stressing = equal(startup.arguments(), "stress");
    if ((startup.arguments()[0] && !cross && !cancel && !stressing) || cpus < 2) {
        line("CHANNELS FAIL stage=configuration");
        return 1;
    }
    const auto clients = fan ? cpus - 1 : cpus;
    const auto participants = cancel || stressing ? 1u : clients;
    benchmark::Layout layout{sizeof(Team)};
    const auto times = layout.reserve<u64>(participants * batches);
    auto memory = create_memory(layout.pages());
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
    auto &team = *::new (mapping->data()) Team{participants, grants, subjects};
    if (subjects) {
        const auto subject = current_subject();
        if (!subject)
            return 1;
        team.expected = *subject;
    }
    times.bind(&team, team.times);
    u64 elapsed{};
    Text<256> out;
    if (stressing) {
        if (!stress(team, cpus)) {
            line(out.append("CHANNELS STRESS FAIL stage=").append(team.diagnostic()).c_str());
            return 1;
        }
        line(out.append("CHANNELS STRESS PASS cpus=").decimal(cpus).c_str());
        return 0;
    }
    const auto mode = cancel ? Mode::cancel : cross ? Mode::cross : Mode::local;
    if (!(fan ? fan_in(team, elapsed, workers) : run(team, mode, elapsed)) || team.stopped()) {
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
    const auto samples = clients * batches;
    const auto completed = samples * (fan ? fan_width : width);
    const auto rank = benchmark::percentiles(team.times.data(), samples);
    out.append(fan ? "FANIN PASS cpus=" : "CHANNELS PASS cpus=")
        .decimal(cpus)
        .append(" cross=")
        .decimal(cross)
        .append(" grants=")
        .decimal(grants ? completed : 0)
        .append(fan ? " clients=" : " pairs=")
        .decimal(clients)
        .append(" batch=")
        .decimal(fan ? fan_width : width)
        .append(" samples=")
        .decimal(samples)
        .append(" completed=")
        .decimal(completed);
    if (subjects)
        out.append(" queries=").decimal(completed);
    if (!fan)
        out.append(" busy=").decimal(team.flags[queued]);
    out.append(" elapsed_tsc=")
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
    return !out.truncated() && print(out) == Status::ok ? 0 : 1;
}
