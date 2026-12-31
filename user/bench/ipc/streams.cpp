#include "bench/measure.hpp"
#include "client/console.hpp"
#include "protocol/echo.hpp"
#include "protocol/files.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;
constexpr u32 batches = 2048;
constexpr u32 width = abi::depth;
constexpr u32 total = width * batches;
constexpr u64 watchdog_ms = 5000;
static_assert(width == 16);

// Each client writes only its own cache line in the measured loop. The
// coordinator sleeps until both clients have drained their final batch.
struct Shared {
    static constexpr u32 ready = 3, start = 4, done = 3 << 3, release = 1 << 5, stop = 1 << 6;

    struct alignas(64) Counter {
        u32 value{};

        u32 load() const { return __atomic_load_n(&value, __ATOMIC_ACQUIRE); }

        void store(u32 count) { __atomic_store_n(&value, count, __ATOMIC_RELEASE); }
    };

    Counter progress[2];
    u32 state{}, reported{};
    char reason[48]{};

    u32 flags() const { return __atomic_load_n(&state, __ATOMIC_ACQUIRE); }

    bool fail(const char *stage) {
        if (!__atomic_exchange_n(&reported, 1, __ATOMIC_RELAXED))
            copy_string(reason, sizeof(reason), stage);
        __atomic_fetch_or(&state, stop, __ATOMIC_RELEASE);
        wake_word(state, 3);
        return false;
    }

    bool signal(u32 flag) {
        if (__atomic_fetch_or(&state, flag, __ATOMIC_ACQ_REL) & stop)
            return false;
        return wake_word(state, 3) >= 0 || fail("wake");
    }

    bool wait(u32 target) {
        u32 previous[2]{};
        for (;;) {
            const auto current = flags();
            if (current & stop)
                return false;
            if ((current & target) == target)
                return true;
            const auto status = wait_word(state, current, watchdog_ms);
            if (status == Status::ok || status == Status::conflict)
                continue;
            if (status != Status::timeout)
                return fail("barrier");
            if (current != flags())
                continue;
            // A slow guest can keep running while both clients make progress.
            if (!(current & start) || (current & done) == done)
                return fail("barrier timeout");
            for (u32 i = 0; i < 2; ++i) {
                const auto count = progress[i].load();
                if (count == previous[i] && !(current & (1u << (3 + i))))
                    return fail("stalled client");
                previous[i] = count;
            }
        }
    }
};

static_assert(sizeof(Shared) <= page_size);

template <Slot target> bool batch(Shared &shared, EventLoop &loop, Handle port, u64 base) {
    auto request = target == Slot::echo ? message(EchoOp::ping) : message(FileOp::stat);
    for (u32 i = 0; i < width; ++i) {
        const auto cookie = base + i;
        if constexpr (target == Slot::echo) {
            request.args[0] = cookie;
            request.args[1] = ~cookie;
        } else {
            // These two directories are permanent, regardless of /tmp contents.
            copy_string(request.text, sizeof(request.text), i & 1 ? "/boot" : "/");
        }
        if (loop.post(port, cookie, request) != Status::ok)
            return shared.fail("submit");
    }

    u32 seen = 0;
    for (u32 i = 0; i < width; ++i) {
        Event event;
        const auto status = loop.wait(event, watchdog_ms);
        if (status != Status::ok)
            return shared.fail(describe(status));
        if (shared.flags() & Shared::stop)
            return false;
        if (event.kind != Kind::response || event.memory || event.token)
            return shared.fail("unexpected event");
        if (event.status != Status::ok)
            return shared.fail(describe(event.status));
        const auto index = event.cookie - base;
        if (index >= width || (seen & (1u << index)))
            return shared.fail("cookie");
        seen |= 1u << index;
        const auto &out = event.message;
        if constexpr (target == Slot::echo) {
            if (out.op != request.op || out.length || out.args[0] != event.cookie ||
                out.args[1] != ~event.cookie)
                return shared.fail("echo payload");
        } else {
            const bool boot = index & 1;
            if (out.args[0] != 1 || out.args[1] || out.length != (boot ? 4u : 1u) ||
                !equal(out.text, boot ? "boot" : "/"))
                return shared.fail("directory metadata");
        }
    }
    return true;
}

template <Slot target> bool client(Shared &shared) {
    constexpr u32 id = target == Slot::echo ? 0 : 1;
    constexpr u32 mask = 1u << id;
    if (set_affinity(mask) != Status::ok || cpu() != id || affinity() != mask)
        return shared.fail("client affinity");
    EventLoop loop;
    const auto port = service(target);
    const auto prefix = u64(environment().pid) << 32;
    // Fault in the client's stack and exercise its service before timing.
    if (!batch<target>(shared, loop, port, prefix + total) || !shared.signal(mask) ||
        !shared.wait(Shared::start))
        return false;
    for (u32 offset = 0; offset < total; offset += width) {
        if ((shared.flags() & Shared::stop) || !batch<target>(shared, loop, port, prefix + offset))
            return false;
        shared.progress[id].store(offset + width);
    }
    Event extra;
    if (loop.try_pop(extra))
        return shared.fail("extra reply");
    if (!shared.progress[1 - id].load())
        return shared.fail("no overlap");
    if (cpu() != id || affinity() != mask)
        return shared.fail("migration");
    // Keep exit and address-space reclamation outside the measured interval.
    return shared.signal(mask << 3) && shared.wait(Shared::release);
}

bool measure(Shared &shared, u64 &elapsed) {
    const auto original = affinity();
    if (!original || set_affinity(1) != Status::ok)
        return shared.fail("timer affinity");
    ScopeExit restore{[&] {
        if (set_affinity(original) != Status::ok)
            shared.fail("restore affinity");
    }};
    if (!shared.wait(Shared::ready))
        return false;
    if (cpu() != 0)
        return shared.fail("timer cpu");
    const auto begin = benchmark::timestamp();
    if (!shared.signal(Shared::start) || !shared.wait(Shared::done))
        return false;
    const auto end = benchmark::timestamp();
    if (end <= begin || cpu() != 0)
        return shared.fail("timer");
    elapsed = end - begin;
    if (shared.progress[0].load() != total || shared.progress[1].load() != total)
        return shared.fail("incomplete");
    return shared.signal(Shared::release);
}
} // namespace

int app_main(const abi::Startup &) {
    const auto cpus = statistics().cpus;
    auto object = create_memory(1);
    if (cpus < 2 || cpus > abi::max_cpus || !object) {
        line("STREAMS FAIL stage=setup");
        return 1;
    }
    auto page = Mapping::map(object->get(), true);
    if (!page) {
        line("STREAMS FAIL stage=share");
        return 1;
    }
    object->reset();
    auto &shared = *::new (page->data()) Shared{};
    u64 elapsed{};
    bool measured = false;
    {
        // Keep diagnostics on the parent's clean rings even if a client
        // exits with unanswered requests or a partially submitted batch.
        u32 children[2]{};
        ScopeExit reap{[&] {
            for (auto pid : children) {
                if (!pid)
                    continue;
                const auto child = wait_process(pid);
                if (!child || child->code || child->vector != -1)
                    shared.fail("client exit");
            }
        }};
        for (u32 i = 0; i < 2 && !(shared.flags() & Shared::stop); ++i) {
            const auto pid = fork_process();
            if (!pid) {
                shared.fail("fork");
                break;
            }
            if (!*pid) {
                reap.release();
                const bool ok = i ? client<Slot::filesystem>(shared) : client<Slot::echo>(shared);
                return ok ? 0 : 1;
            }
            children[i] = *pid;
        }
        if (!(shared.flags() & Shared::stop))
            measured = measure(shared, elapsed);
    }
    const bool failed = (shared.flags() & Shared::stop) || !measured;
    Text<150> out;
    if (failed)
        out.append("STREAMS FAIL stage=").append(shared.reason);
    else
        out.append("STREAMS PASS cpus=").decimal(cpus).append(" batch=").decimal(width);
    out.append(" echo=")
        .decimal(shared.progress[0].load())
        .append(" tmpfs=")
        .decimal(shared.progress[1].load())
        .append(" elapsed_tsc=")
        .decimal(elapsed);
    line(out.c_str());
    return failed ? 1 : 0;
}
