#include "drain.hpp"
#include "bench/lanes.hpp"
#include "bench/measure.hpp"
#include "client/files.hpp"
#include "protocol/echo.hpp"
#include <xc/async/executor.hpp>

namespace {
using namespace services;
using benchmark::Array;
using benchmark::timestamp;

enum class Interface { call, ring, scope };
enum class Load { one, pair, crowd, varied };
constexpr unsigned rounds = 256;
constexpr unsigned max_batch = 4;
constexpr unsigned slots = 2 * max_batch - 1;

// The probe counts actual enter calls on its own rings. The services
// and other clients can execute independently.
struct Measured : EventLoop {
    u64 entries{};
    unsigned frames{};

    Status wait_until(Event &event, Deadline alarm) {
        if (try_pop(event))
            return Status::ok;
        if (!entries && async::detail::active)
            frames = slots - std::popcount(async::detail::active->free);
        ++entries;
        return submit_and_wait(event, alarm);
    }

    Status flush() {
        ++entries;
        return EventLoop::flush();
    }
};

struct Packet {
    Handle port;
    Message data;
    Ticket ticket;
    u64 value;

    void prepare(unsigned lane, unsigned round, unsigned index, bool mixed) {
        value = (u64(lane) << 32) + round * max_batch + index;
        if (mixed && (value & 1)) {
            port = service(Slot::filesystem);
            data = message(FileOp::stat);
            copy_string(data.text, sizeof(data.text), "/tmp");
        } else {
            port = service(Slot::echo);
            data = message(EchoOp::ping);
            data.args[0] = value;
        }
    }

    bool valid() const {
        if (port == service(Slot::echo))
            return data.op == u32(EchoOp::ping) && data.args[0] == value;
        return data.args[0] == 1 && data.length == 3 && equal(data.text, "tmp");
    }
};

using Driver = async::Executor<Measured>;

async::Task<Result<>> batch(Driver &exec, Packet *packets, unsigned width) {
    if (width == 1) {
        auto rc = co_await exec.exchange(packets->port, packets->data);
        if (rc != Status::ok)
            co_return std::unexpected(rc);
        co_return Result<>{};
    }
    const auto half = width / 2;
    auto [a, b] =
        co_await async::join(batch(exec, packets, half), batch(exec, packets + half, width - half));
    co_return a ? b : a;
}

bool direct(Measured &loop, Packet *packets, unsigned width, bool exclusive) {
    for (unsigned i = 0; i < width; ++i) {
        auto &p = packets[i];
        if (exclusive) {
            ++loop.entries;
            auto event = loop.call(p.port, p.data);
            if (event.status != Status::ok)
                return false;
            p.data = event.message;
        } else {
            auto ticket = loop.post(p.port, 0, p.data);
            if (!ticket)
                return false;
            p.ticket = *ticket;
        }
    }
    if (exclusive)
        return true;
    for (unsigned i = 0; i < width; ++i) {
        Event event;
        if (loop.wait_until(event, {}) != Status::ok || !event.ticket() ||
            event.status != Status::ok || event.memory)
            return false;
        unsigned j = 0;
        while (j < width && packets[j].ticket != event.ticket())
            ++j;
        if (j == width)
            return false;
        packets[j].data = event.message;
        packets[j].ticket = {};
    }
    return true;
}

struct alignas(64) Sample {
    u64 begin{}, end{}, completed{}, entries{};
    unsigned frames{};
};

bool measure(Interface api, Load load) {
    const unsigned lanes = load == Load::one || load == Load::pair ? 1 : cpu_count();
    Array<Sample> results(lanes);
    Array<u64, 64> latency(usize(lanes) * rounds);
    if (!results || !latency)
        return false;
    if (!benchmark::together(lanes, [&](benchmark::Lane &lane) {
            Measured loop;
            Driver exec(loop);
            auto &mine = results[lane.id];
            auto *costs = latency.data() + lane.id * rounds;
            Packet packets[max_batch];
            for (unsigned round = 0; round <= rounds; ++round) {
                unsigned width = load == Load::one ? 1 : load == Load::pair ? 2 : max_batch;
                if (load == Load::varied && round)
                    width = 1 + (round + lane.id) % max_batch;
                for (unsigned i = 0; i < width; ++i)
                    packets[i].prepare(lane.id, round, i, load != Load::one);
                const auto start = timestamp();
                const bool ok =
                    api == Interface::scope
                        ? bool(exec.run<slots, 512>(
                              [&] { return batch(exec, packets, width); },
                              [](const Event &, UniqueHandle) { return Status::invalid; }))
                        : direct(loop, packets, width, api == Interface::call);
                const auto elapsed = timestamp() - start;
                if (!ok)
                    return lane.fail("dispatch");
                for (unsigned i = 0; i < width; ++i)
                    if (!packets[i].valid())
                        return lane.fail("content");
                if (!round) {
                    mine.frames = loop.frames;
                    if (mine.frames != (api == Interface::scope ? 2 * width - 1 : 0))
                        return lane.fail("frames");
                    mine.entries = loop.entries;
                    if (!lane.meet())
                        return false;
                    mine.begin = timestamp();
                } else {
                    mine.completed += width;
                    costs[round - 1] = elapsed;
                }
            }
            mine.end = timestamp();
            mine.entries = loop.entries - mine.entries;
            Event stale;
            return !loop.try_pop(stale) || lane.fail("stale");
        }))
        return false;
    u64 begin = forever, end = 0, completed = 0, entries = 0;
    for (const auto &s : results) {
        begin = min(begin, s.begin);
        end = max(end, s.end);
        completed += s.completed;
        entries += s.entries;
    }
    auto q = benchmark::percentiles(latency.data(), usize(lanes) * rounds);
    Text<240> row;
    line(row.append("ASYNC PASS cpus=")
             .decimal(cpu_count())
             .append(" elapsed_tsc=")
             .decimal(end - begin)
             .append(" completed=")
             .decimal(completed)
             .append(" rpc_per_gtsc=")
             .decimal(completed * 1000000000 / (end - begin))
             .append(" frames=")
             .decimal(results[0].frames)
             .append(" enters=")
             .decimal(entries)
             .append(" p50=")
             .decimal(q.p50)
             .append(" p95=")
             .decimal(q.p95)
             .append(" p99=")
             .decimal(q.p99)
             .c_str());
    return true;
}
} // namespace

int app_main(const abi::Startup &startup) {
    const benchmark::Affinity mask;
    if (!mask || pin_cpu(0) != Status::ok)
        return 1;
    ScopeExit restore{[&] { (void)mask.apply(); }};

    if (equal(startup.arguments(), "drain"))
        return benchmark::drain::check() ? 0 : 1;

    struct Case {
        const char *name;
        Interface api;
        Load load;
    };

    constexpr Case cases[]{
        {"call1", Interface::call, Load::one},      {"ring1", Interface::ring, Load::one},
        {"scope1", Interface::scope, Load::one},    {"call2", Interface::call, Load::pair},
        {"ring2", Interface::ring, Load::pair},     {"scope2", Interface::scope, Load::pair},
        {"ring4", Interface::ring, Load::crowd},    {"scope4", Interface::scope, Load::crowd},
        {"ringmix", Interface::ring, Load::varied}, {"scopemix", Interface::scope, Load::varied}};
    for (auto &[name, api, load] : cases)
        if (equal(startup.arguments(), name))
            return measure(api, load) ? 0 : 1;
    return 1;
}
