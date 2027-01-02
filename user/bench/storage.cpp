// Native I/O baseline for isolated system disks. Never shipped in the
// normal archive. See docs/benchmarks/storage/root.md for sample scopes.
#include "bench/measure.hpp"
#include "client/console.hpp"
#include "client/file_io.hpp"
#include "client/files.hpp"
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;
constexpr usize samples = 192;
constexpr usize burst = abi::depth;
constexpr usize inline_size = 96;

struct Sample {
    u64 ns[samples];
    u64 start, end, bytes;

    void report(bool disk, const char *kind, const char *op, unsigned id, usize count) {
        const auto ranks = benchmark::percentiles(ns, count);
        println("IO {} {} {} {} {} {} {} {} {} {} {} {}", kind, disk ? "ext2" : "tmp", id, op,
                count, bytes, start, end, ranks.p50, ranks.p95, ranks.p99, ns[count - 1]);
    }
};

struct Gate {
    u32 ready;

    bool meet(unsigned participants) {
        if (participants == 1)
            return true;
        if (__atomic_add_fetch(&ready, 1, __ATOMIC_ACQ_REL) == 2)
            return wake_word(ready) >= 0;
        auto limit = Deadline::after(5000);
        while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) != 2) {
            auto rc = wait_word_until(ready, 1, limit);
            if (rc != Status::ok && rc != Status::conflict)
                return false;
        }
        return true;
    }
};

struct Shared {
    Gate gate[3];
    alignas(64) Sample result[2][2];
    abi::Statistics live;
};

struct Plan {
    const char *name;
    usize bytes;
    bool disk, second;
    unsigned clients;
    bool batch{}, sync{};
};

u32 step(u32 &x) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

bool burst_read(Handle port, Handle lease, u8 *out, Sample &sample, usize count) {
    EventLoop loop;
    Ticket tickets[burst]{};
    u64 clocks[burst]{};
    static_assert(samples % burst == 0);
    auto limit = Deadline::after(5000);
    sample.start = clock_ns();
    for (usize i = 0; i < count; i += burst) {
        for (usize k = 0; k < burst; ++k) {
            auto req = message(FileOp::read_at);
            req.args[0] = lease.value;
            req.args[1] = (i + k) * inline_size;
            req.args[2] = inline_size;
            clocks[k] = clock_ns();
            auto t = loop.post(port, k, req);
            if (!t)
                return false;
            tickets[k] = *t;
        }
        for (usize k = 0; k < burst; ++k) {
            Event event{};
            auto status = loop.wait_until(event, limit);
            auto now = clock_ns();
            auto index = event.cookie;
            if (status != Status::ok || event.kind != Kind::response ||
                event.status != Status::ok || index >= burst || !tickets[index] ||
                event.ticket() != tickets[index] || event.message.args[0] != inline_size ||
                event.message.length != inline_size)
                return false;
            sample.ns[i + index] = now - clocks[index];
            tickets[index] = {};
            memcpy(out + (i + index) * inline_size, event.message.text, inline_size);
        }
    }
    sample.end = clock_ns();
    return true;
}

bool client(Shared &shared, const Plan &plan, unsigned id, usize count, u32 seed) {
    const bool disk = id ? plan.second : plan.disk;
    const char *path = disk ? (id ? "/ioB" : "/ioA") : (id ? "/tmp/ioB" : "/tmp/ioA");
    auto target = fs::resolve(path);
    if (!target)
        return false;
    auto port = target->port;
    auto lease = create_lease(port);
    if (!lease ||
        fs::open(*target, lease->get(), fs::access_mask | fs::create | fs::exclusive) != Status::ok)
        return false;
    usize sizes[samples], total = 0;
    constexpr usize varied[] = {37, 513, 4093, 12289};
    u32 selection = seed;
    for (usize i = 0; i < count; ++i) {
        sizes[i] = plan.bytes ? plan.bytes : varied[step(selection) % 4];
        total += sizes[i];
    }
    auto pages = Mapping::allocate(align_up(2 * total) / page_size);
    if (!pages)
        return false;
    auto *data = pages->data(), *out = data + total;
    u32 rng = seed + id;
    for (usize i = 0; i < total; ++i)
        data[i] = u8(step(rng));
    memset(out, 0, total);
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (!shared.gate[pass].meet(plan.clients))
            return false;
        auto &result = shared.result[id][pass];
        result.bytes = total;
        if (plan.batch && pass) {
            if (!burst_read(port, lease->get(), out, result, count))
                return false;
        } else {
            auto op = pass ? FileOp::read_at : FileOp::write_at;
            usize offset = 0;
            result.start = clock_ns();
            for (usize i = 0; i < count; ++i) {
                auto start = clock_ns();
                auto rc = fs::transfer(port, lease->get(), op, (pass ? out : data) + offset,
                                       sizes[i], offset);
                auto stop = clock_ns();
                if (!rc || rc->count != sizes[i] || rc->offset != offset)
                    return false;
                result.ns[i] = stop - start;
                if (plan.sync && !pass) {
                    if (fs::sync(port) != Status::ok)
                        return false;
                    result.ns[i] = clock_ns() - stop;
                }
                offset += sizes[i];
            }
            result.end = clock_ns();
        }
        if (!id && !pass)
            shared.live = statistics();
    }
    if (memcmp(data, out, total) || !shared.gate[2].meet(plan.clients))
        return false;
    lease->reset();
    return fs::remove(*target, false) == Status::ok;
}

bool run(Plan plan, bool warm, u32 seed) {
    const auto before = statistics();
    auto region = create_memory(align_up(sizeof(Shared)) / page_size);
    if (!region)
        return false;
    auto memory = Mapping::map(region->get(), true);
    if (!memory)
        return false;
    auto &shared = *::new (memory->data()) Shared{};
    const auto n = warm ? burst : plan.sync ? 64 : samples;
    u64 child = 0;
    if (plan.clients == 2) {
        auto pid = fork_process();
        if (!pid)
            return false;
        if (!*pid)
            exit_process(client(shared, plan, 1, n, seed) ? 0 : 3);
        child = *pid;
    }
    bool ok = client(shared, plan, 0, n, seed);
    if (child) {
        auto done = wait_process(child);
        if (!done || done->vector != -1 || done->code)
            return false;
    }
    const auto after = statistics();
    if (!ok || fs::sync(plan.disk ? "/" : "/tmp") != Status::ok)
        return false;
    if (!warm) {
        for (unsigned i = 0; i < plan.clients; ++i) {
            bool disk = i ? plan.second : plan.disk;
            if (!plan.batch)
                shared.result[i][0].report(disk, plan.name, plan.sync ? "sync" : "write", i, n);
            if (!plan.sync)
                shared.result[i][1].report(disk, plan.name, "read", i, n);
        }
        println("COST {} {} {} {} {} {} {} {}", plan.name, plan.disk ? "ext2" : "tmp",
                after.submissions - before.submissions, after.ipc_grants - before.ipc_grants,
                after.ipc_queued - before.ipc_queued,
                after.context_switches - before.context_switches,
                after.demand_faults - before.demand_faults, before.free_pages);
        const auto &s = shared.live;
        println("LIVE {} {} {} {} {} {} {} {}", plan.name, plan.disk ? "ext2" : "tmp", s.processes,
                s.threads, s.free_pages, s.memory_objects, s.handles, s.in_flight);
    }
    return true;
}
} // namespace

int app_main(const xc::abi::Startup &program) {
    if (service(Slot::block) || service(Slot::device) || !service(Slot::root))
        return 2;
    bool warm = equal(program.arguments(), "warm");
    bool reverse = equal(program.arguments(), "second");
    const u32 seed = reverse ? 0x75213693 : 0x8c0deb77;
    for (unsigned run_index = 0; run_index < 2; ++run_index) {
        bool disk = bool(run_index) ^ reverse;
        Plan plans[] = {{"small", inline_size, disk, disk, 1},
                        {"large", 16384, disk, disk, 1},
                        {"dual", 4096, disk, disk, 2},
                        {"queue", inline_size, disk, disk, 1, true},
                        {"flush", 512, disk, disk, 1, false, true}};
        for (const auto &p : plans)
            if (!run(p, warm, seed)) {
                println("FAILED {} {}", p.name, disk ? "ext2" : "tmp");
                return 1;
            }
    }
    if (!run({"mixed", 4096, reverse, !reverse, 2}, warm, seed))
        return 1;
    if (!warm)
        for (unsigned index = 0; index < 2; ++index) {
            const bool disk = bool(index) ^ reverse;
            if (!run({"held", 0, disk, disk, 1}, false, seed ^ 0x39dca381))
                return 1;
        }
    line("ROOT IO PASS");
    return 0;
}
