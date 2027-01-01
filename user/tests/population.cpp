#include "client/console.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>

namespace {
using namespace services;

// A test population, independent of the kernel's slot layout and quotas.
constexpr u32 families = 137, siblings = 2, local = 24, waves = 3;
constexpr u32 clients = families * siblings;
constexpr u64 timeout_ms = 5000;

struct Gate {
    u32 count{};

    bool arrive(u32 target = 1) {
        const auto next = __atomic_add_fetch(&count, 1, __ATOMIC_ACQ_REL);
        return next < target || wake_word(count, ~usize{}) >= 0;
    }

    bool wait(u32 target, Deadline deadline) {
        for (;;) {
            const auto observed = __atomic_load_n(&count, __ATOMIC_ACQUIRE);
            if (observed >= target)
                return true;
            const auto budget = deadline.remaining();
            if (!budget)
                return false;
            const auto rc = wait_word(count, observed, budget);
            if (rc != Status::ok && rc != Status::conflict)
                return false;
        }
    }
};

struct Shared {
    Gate ready, go;
    u64 tids[clients + local]{};
};

static_assert(sizeof(Shared) <= page_size);

struct Proof {
    u64 pid, tid;
    u32 wave, index;
};

struct Worker {
    Shared *shared;
    Handle port;
    Deadline deadline;
    u32 wave, index;

    bool ready() const {
        shared->tids[index] = thread_id();
        return shared->ready.arrive(clients + local) && shared->go.wait(1, deadline);
    }

    bool exchange() const {
        auto memory = create_memory(1);
        if (!memory)
            return false;
        auto mapping = Mapping::map(memory->get(), true);
        if (!mapping)
            return false;
        const auto me = thread_id();
        ::new (mapping->data()) Proof{environment().pid, me, wave, index};
        if (!ready())
            return false;

        EventLoop loop;
        Message message{};
        message.args[0] = index;
        while (deadline.remaining()) {
            const auto ticket = loop.post(port, me, message, memory->get(), Rights::read);
            Event event{};
            if (!ticket || loop.wait_until(event, deadline) != Status::ok ||
                event.ticket() != *ticket || event.cookie != me)
                return false;
            if (event.status == Status::busy) {
                // The inbox is bounded. A completed refusal owns no grant.
                yield();
                continue;
            }
            return event.status == Status::ok && event.message.args[0] == index &&
                   event.message.args[1] == wave;
        }
        return false;
    }

    static i32 run(void *arg) {
        auto &worker = *static_cast<Worker *>(arg);
        const bool ok = worker.port ? worker.exchange() : worker.ready();
        return ok ? i32(worker.index + 1) : 0;
    }
};

bool child(Shared &shared, Handle port, Deadline deadline, u32 wave, u32 family) {
    Worker workers[siblings]{};
    Thread threads[siblings];
    for (u32 i = 0; i < siblings; ++i) {
        workers[i] = {&shared, port, deadline, wave, family * siblings + i};
        if (threads[i].start(Worker::run, &workers[i]) != Status::ok)
            return false;
    }
    for (u32 i = 0; i < siblings; ++i) {
        const auto tid = threads[i].id();
        const auto at = workers[i].index;
        if (threads[i].join() != i32(at + 1) || shared.tids[at] != tid)
            return false;
    }
    return true;
}

struct Ids {
    u64 pids[families]{}, tids[local]{};

    // Repeat these checks with the next population live. A stale ID must
    // never reach its replacement, wherever the allocator placed it.
    bool retired() const {
        for (const auto pid : pids)
            if (wait_process(pid) != std::unexpected(Status::missing))
                return false;
        for (const auto tid : tids)
            if (set_affinity(1, tid) != Status::invalid ||
                detail::invoke(abi::Call::join, tid) != i64(Status::invalid))
                return false;
        return true;
    }
};

bool serve(const Shared &shared, const Ids &ids, Deadline deadline, u32 wave) {
    bool seen[clients]{};
    EventLoop loop;
    for (u32 i = 0; i < clients; ++i) {
        Event request{};
        if (loop.wait_until(request, deadline) != Status::ok || !request.token() || !request.memory)
            return false;
        UniqueHandle grant{request.memory};
        const auto index = request.message.args[0];
        if (request.kind != Kind::request || index >= clients || seen[index] ||
            request.source != ids.pids[index / siblings] || request.origin != shared.tids[index])
            return false;
        seen[index] = true;
        const auto info = inspect(grant.get());
        auto page = Mapping::map(grant.get());
        if (!info || info->rights != Rights::read || !page)
            return false;
        const auto &proof = *page->data<const Proof>();
        if (proof.index != index || proof.wave != wave || proof.pid != request.source ||
            proof.tid != request.origin)
            return false;
        request.message.args[1] = wave;
        if (reply(request.token(), Status::ok, request.message) != Status::ok)
            return false;
    }
    return true;
}

const char *populate(const abi::Statistics &baseline, u32 wave, const Ids &before, Ids &ids) {
    auto signal = create_memory(1);
    auto channel = create_channel();
    if (!signal || !channel)
        return "objects";
    auto mapping = Mapping::map(signal->get(), true);
    if (!mapping)
        return "shared";
    auto &shared = *::new (mapping->data()) Shared{};
    Worker workers[local]{};
    Thread threads[local];
    u32 born = 0;
    ScopeExit rollback{[&] {
        channel->reset();
        shared.go.arrive();
        for (u32 i = 0; i < born; ++i)
            (void)wait_process(ids.pids[i]);
    }};
    const auto deadline = Deadline::after(timeout_ms);
    for (; born < families; ++born) {
        const auto pid = fork_process();
        if (!pid)
            return "fork";
        if (!*pid)
            exit_process(child(shared, channel->get(), deadline, wave, born) ? i32(born + 1) : 0);
        ids.pids[born] = *pid;
    }
    for (u32 i = 0; i < local; ++i) {
        workers[i] = {&shared, {}, deadline, wave, clients + i};
        if (threads[i].start(Worker::run, &workers[i]) != Status::ok)
            return "start";
        ids.tids[i] = threads[i].id();
    }
    if (!shared.ready.wait(clients + local, deadline))
        return "arrival";
    const auto peak = statistics();
    if (peak.processes != baseline.processes + families ||
        peak.threads != baseline.threads + families + clients + local ||
        peak.memory_objects != baseline.memory_objects + clients + 1)
        return "peak";
    if (wave && !before.retired())
        return "reuse";
    if (!shared.go.arrive() || !serve(shared, ids, deadline, wave))
        return "anonymous";
    for (u32 i = 0; i < local; ++i)
        if (threads[i].join() != i32(clients + i + 1) || shared.tids[clients + i] != ids.tids[i])
            return "join";
    while (born) {
        const auto process = wait_process(ids.pids[born - 1]);
        if (!process || process->vector != -1 || process->code != i32(born))
            return "wait";
        --born;
    }
    rollback.release();
    return ids.retired() ? nullptr : "stale";
}

bool recovered(const abi::Statistics &expected, bool pages) {
    const auto deadline = Deadline::after(timeout_ms);
    do {
        const auto now = statistics();
        if (now.processes == expected.processes && now.threads == expected.threads &&
            now.memory_objects == expected.memory_objects && now.handles == expected.handles &&
            now.in_flight == expected.in_flight &&
            (!pages || now.free_pages == expected.free_pages))
            return true;
        sleep_ms(1);
    } while (deadline.remaining());
    return false;
}

i32 expire(void *arg) {
    if (!static_cast<Gate *>(arg)->wait(1, Deadline::after(20000)))
        exit_process(125);
    return 0;
}
} // namespace

int app_main(const xc::abi::Startup &) {
    Gate done;
    Thread watchdog;
    if (watchdog.start(expire, &done) != Status::ok)
        return 1;
    ScopeExit finish{[&] { done.arrive(); }};

    Ids previous;
    auto baseline = statistics();
    for (u32 wave = 0; wave < waves; ++wave) {
        Ids current;
        auto *error = populate(baseline, wave, previous, current);
        if (!error && !recovered(baseline, wave != 0))
            error = "resources";
        if (error) {
            Text<96> text;
            line(text.append("POPULATION FAIL stage=")
                     .append(error)
                     .append(" wave=")
                     .decimal(wave)
                     .c_str());
            return 1;
        }
        previous = current;
        if (!wave)
            baseline = statistics(); // Account for lazy stacks and code after warmup.
    }
    Text<120> text;
    line(text.append("POPULATION PASS children=")
             .decimal(families)
             .append(" clients=")
             .decimal(clients)
             .append(" local=")
             .decimal(local)
             .append(" waves=")
             .decimal(waves)
             .append(" transfers=")
             .decimal(waves * clients)
             .c_str());
    return 0;
}
