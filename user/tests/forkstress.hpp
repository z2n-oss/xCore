#pragma once
#include "client/console.hpp"
#include "protocol/echo.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>

namespace forkstress {
using namespace services;
constexpr u64 timeout_ms = 5000;
constexpr u32 rounds = 4;

struct Gate {
    static constexpr u32 cancelled = 1u << 31;
    u32 value{};

    bool arrive() {
        auto count = __atomic_add_fetch(&value, 1, __ATOMIC_ACQ_REL);
        return !(count & cancelled) && wake_word(value, ~usize{}) >= 0;
    }

    void cancel() {
        __atomic_fetch_or(&value, cancelled, __ATOMIC_RELEASE);
        wake_word(value, ~usize{});
    }

    bool wait(u32 target = 1, u64 timeout = timeout_ms) {
        const auto deadline = clock_ms() + timeout;
        for (;;) {
            const auto count = __atomic_load_n(&value, __ATOMIC_ACQUIRE);
            if (count >= target)
                return !(count & cancelled);
            const auto now = clock_ms();
            if (now >= deadline)
                return false;
            auto status = wait_word(value, count, deadline - now);
            if (status != Status::ok && status != Status::conflict)
                return false;
        }
    }
};

struct Shared {
    Gate start, alive, stop_parents, stop_children, done, retire_one;

    void cancel() {
        start.cancel();
        alive.cancel();
        stop_parents.cancel();
        stop_children.cancel();
        done.cancel();
        retire_one.cancel();
    }
};

static_assert(sizeof(Shared) <= page_size);

bool ping() {
    EventLoop loop;
    Event result{};
    auto message = services::message(EchoOp::ping);
    const auto cookie = thread_id();
    message.args[0] = cookie;
    return loop.post(service(Slot::echo), cookie, message) &&
           loop.wait(result, timeout_ms) == Status::ok && result.kind == Kind::response &&
           result.cookie == cookie && result.status == Status::ok &&
           result.message.op == message.op && result.message.args[0] == cookie;
}

bool eventually(auto predicate) {
    const auto deadline = clock_ms() + timeout_ms;
    do {
        if (predicate())
            return true;
        sleep_ms(1);
    } while (clock_ms() < deadline);
    return false;
}

// The supervisor may still have exit notifications to drain. Only a
// sustained limit is a failure outside the deliberate saturation test.
Result<u64> spawn() {
    const auto deadline = clock_ms() + timeout_ms;
    for (;;) {
        auto pid = fork_process();
        if (pid != std::unexpected(Status::limit) || clock_ms() >= deadline)
            return pid;
        sleep_ms(1);
    }
}

struct Children {
    u32 count{};
    u64 pids[page_size / sizeof(u64)]{};

    bool collect(bool fault = false) {
        bool ok = true;
        while (count) {
            const auto pid = pids[--count];
            if (!pid)
                continue;
            auto child = wait_process(pid);
            if (!child || child->vector != (fault ? 6 : -1) ||
                child->code != (fault ? -1 : i32(count + 1)) ||
                wait_process(pid) != std::unexpected(Status::missing))
                ok = false;
        }
        return ok;
    }

    ~Children() { (void)collect(); }
};

bool group(auto work) {
    auto memory = create_memory(1);
    if (!memory)
        return false;
    auto mapping = Mapping::map(memory->get(), true);
    if (!mapping)
        return false;
    auto &shared = *::new (mapping->data()) Shared{};
    Children children;
    // Wake blocked descendants before the parent joins on an early return.
    ScopeExit abort{[&] { shared.cancel(); }};
    if (!work(shared, children) || children.count)
        return false;
    abort.release();
    return true;
}

// Keep all other children alive while reclaiming and refilling one slot.
// A stale ID must stay invalid even when the replacement is running.
bool replace_one(Shared &shared, Children &children) {
    if (!shared.retire_one.arrive())
        return false;
    const auto old = children.pids[0];
    auto result = wait_process(old);
    if (!result || result->vector != -1 || result->code != 1)
        return false;
    children.pids[0] = 0;
    auto pid = spawn();
    if (!pid)
        return false;
    if (!*pid)
        exit_process(shared.alive.arrive() && shared.stop_children.wait() ? 1 : 0);
    children.pids[0] = *pid;
    return *pid != old && shared.alive.wait(children.count + 1) &&
           wait_process(old) == std::unexpected(Status::missing);
}

bool saturate(u32 &slots) {
    return group([&](Shared &shared, Children &children) {
        const auto baseline = statistics();
        bool confirmed = false;
        while (children.count < sizeof(children.pids) / sizeof(children.pids[0])) {
            auto pid = !children.count || children.count < slots ? spawn() : fork_process();
            if (!pid) {
                if (pid.error() != Status::limit || !children.count || children.count < slots)
                    return false;
                if (confirmed) {
                    slots = children.count;
                    return replace_one(shared, children) && shared.stop_children.arrive() &&
                           children.collect();
                }
                if (!shared.alive.wait(children.count) || !ping())
                    return false;
                const auto full = statistics();
                if (full.processes != baseline.processes + children.count ||
                    full.threads != baseline.threads + children.count)
                    return false;
                confirmed = true;
                continue;
            }
            if (!*pid) {
                auto &release = children.count ? shared.stop_children : shared.retire_one;
                const auto ok = shared.alive.arrive() && release.wait();
                exit_process(ok ? i32(children.count + 1) : 0);
            }
            // A late notification can release another slot. Keep every
            // admitted child alive and require another confirmed limit.
            confirmed = false;
            children.pids[children.count++] = *pid;
        }
        return false;
    });
}

i32 temporary(void *) {
    auto page = Mapping::allocate(8);
    if (!page)
        return 0;
    const auto id = thread_id();
    auto *data = page->data<volatile u64>();
    for (usize i = 0; i < 8; ++i)
        data[i * page_size / sizeof(u64)] = id;
    auto copy = page->snapshot();
    if (!copy)
        return 0;
    *copy->data<volatile u64>() = ~id;
    return data[0] == id && *copy->data<volatile u64>() == ~id ? i32(id) : 0;
}

struct Churn {
    Gate warm;
    u32 entered{};

    static i32 run(void *argument) {
        auto &self = *static_cast<Churn *>(argument);
        const auto mask = affinity();
        const auto deadline = clock_ms() + timeout_ms;
        for (unsigned i = 0; clock_ms() < deadline; ++i) {
            Thread thread;
            if (i)
                __atomic_fetch_or(&self.entered, 1, __ATOMIC_RELEASE);
            if (thread.start(temporary, nullptr, mask) != Status::ok)
                break;
            if (i)
                __atomic_fetch_or(&self.entered, 2, __ATOMIC_RELEASE);
            const auto id = thread.id();
            auto result = thread.join();
            if (!result || u32(*result) != u32(id) || (!i && !self.warm.arrive()))
                break;
        }
        exit_process(0);
    }
};

// Complete one checked create/join cycle, then stop the process while a
// sibling on a different CPU keeps creating and reclaiming threads.
[[noreturn]] void stop_busy(u32 id, u32 cpus, bool fault) {
    Churn churn;
    Thread sibling;
    if (sibling.start(Churn::run, &churn, 1ull << ((id + 1) % cpus)) != Status::ok ||
        !churn.warm.wait())
        exit_process(0);
    const u32 target = id % 2 ? 2 : 1;
    const auto deadline = clock_ms() + timeout_ms;
    while (!(__atomic_load_n(&churn.entered, __ATOMIC_ACQUIRE) & target)) {
        if (clock_ms() >= deadline)
            exit_process(0);
        asm volatile("pause" ::: "memory");
    }
    if (fault)
        asm volatile("ud2");
    exit_process(i32(id + 1));
}

[[noreturn]] void family(Shared &shared, u32 id, u32 cpus, bool fault) {
    auto fail = [&] {
        shared.cancel();
        exit_process(0);
    };
    if (set_affinity(1ull << id) != Status::ok || cpu() != id)
        fail();
    auto memory = Mapping::allocate(64);
    if (!memory)
        fail();
    auto *pages = memory->data<volatile u32>();
    for (usize i = 0; i < 64; ++i)
        pages[i * page_size / sizeof(u32)] = id + 1;
    if (!shared.start.arrive() || !shared.start.wait(cpus))
        fail();
    auto pid = spawn();
    if (!pid)
        fail();
    if (!*pid) {
        pages[0] = ~id;
        if (!shared.alive.arrive() || !shared.stop_children.wait() || pages[0] != ~id ||
            pages[63 * page_size / sizeof(u32)] != id + 1 || !ping() || !shared.done.arrive())
            fail();
        exit_process(0);
    }
    if (!shared.stop_parents.wait() || pages[0] != id + 1)
        fail();
    stop_busy(id, cpus, fault);
}

bool families(u32 cpus, bool orphan, bool fault) {
    return group([&](Shared &shared, Children &parents) {
        const auto before = statistics();
        for (u32 i = 0; i < cpus; ++i) {
            auto pid = spawn();
            if (!pid)
                return false;
            if (!*pid)
                family(shared, i, cpus, fault);
            parents.pids[parents.count++] = *pid;
        }
        auto population = [&](u32 extra) {
            return eventually([&] {
                const auto now = statistics();
                return now.processes == before.processes + extra &&
                       now.threads == before.threads + extra;
            });
        };
        auto finish = [&] { return shared.stop_children.arrive() && shared.done.wait(cpus); };
        if (!shared.alive.wait(cpus) || !population(2 * cpus))
            return false;
        // Switch between uncollected zombies and children that can only
        // send their final IPC after their parent has been collected.
        if (!orphan && (!finish() || !population(cpus)))
            return false;
        if (!shared.stop_parents.arrive() || !parents.collect(fault))
            return false;
        return (!orphan || finish()) && population(0);
    });
}

bool restored(const abi::Statistics &baseline, bool check_pages) {
    return eventually([&] {
        const auto now = statistics();
        return now.processes == baseline.processes && now.threads == baseline.threads &&
               now.memory_objects == baseline.memory_objects && now.handles == baseline.handles &&
               now.in_flight == baseline.in_flight &&
               (!check_pages || now.free_pages == baseline.free_pages);
    });
}

int limits() {
    constexpr u32 workers = 137;
    const abi::TaskLimits budget{workers + 1, 1};
    if (!restrict_tasks(budget) || task_limits().threads != budget.threads ||
        task_limits().children != budget.children ||
        restrict_tasks({0, 0}) != std::unexpected(Status::invalid) ||
        restrict_tasks({budget.threads + 1, 0}) != std::unexpected(Status::denied))
        return 1;

    struct Blocked {
        Gate ready, release;

        static i32 run(void *argument) {
            auto &test = *static_cast<Blocked *>(argument);
            return test.ready.arrive() && test.release.wait() ? 0 : 1;
        }
    };

    u64 previous{};
    auto baseline = statistics();
    for (unsigned wave = 0; wave < 3; ++wave) {
        Blocked test;
        Thread active[workers], spare;
        ScopeExit cancel{[&] { test.release.cancel(); }};
        for (auto &thread : active)
            if (thread.start(Blocked::run, &test) != Status::ok)
                return 2;
        if (!test.ready.wait(workers) || spare.start(Blocked::run, &test) != Status::limit ||
            restrict_tasks({workers, 0}) != std::unexpected(Status::busy) ||
            task_limits().children != 1 ||
            (previous && set_affinity(1, previous) != Status::invalid) || !test.release.arrive())
            return 3;
        previous = active[workers - 1].id();
        for (auto &thread : active)
            if (thread.join() != 0)
                return 4;
        if (!restored(baseline, wave != 0))
            return 5;
        if (!wave)
            baseline = statistics();
    }

    for (unsigned pass = 0; pass < 2; ++pass) {
        const auto child = fork_process();
        if (!child)
            return 6;
        if (!*child) {
            const auto inherited = task_limits();
            exit_process(inherited.threads == budget.threads && inherited.children == 1 &&
                                 restrict_tasks({1, 0}) &&
                                 fork_process() == std::unexpected(Status::limit)
                             ? 0
                             : 1);
        }
        if (fork_process() != std::unexpected(Status::limit) ||
            restrict_tasks({1, 0}) != std::unexpected(Status::busy))
            return 7;
        const auto result = wait_process(*child);
        if (!result || result->vector != -1 || result->code != 0)
            return 8;
    }
    if (!restrict_tasks({1, 0}) || fork_process() != std::unexpected(Status::limit))
        return 9;
    line("LIMITS PASS threads=138 waves=3 children=1");
    return 0;
}

int run() {
    // wait_process and join have no timeout argument. Bound the whole
    // controller as well as each shared handshake and echo operation.
    Gate finished;
    Thread watchdog;
    auto expire = [](void *argument) -> i32 {
        if (!static_cast<Gate *>(argument)->wait(1, 20000))
            exit_process(125);
        return 0;
    };
    if (watchdog.start(expire, &finished) != Status::ok)
        return 1;
    ScopeExit finish{[&] { (void)finished.arrive(); }};
    auto baseline = statistics();
    const auto cpus = baseline.cpus;
    if (cpus < 2 || cpus > abi::max_cpus)
        return 1;
    u32 slots = 0;
    for (u32 pass = 0; pass <= rounds; ++pass) {
        const auto mode = pass ? pass - 1 : 3;
        const char *stage = nullptr;
        if (!families(cpus, mode & 1, mode & 2))
            stage = "families";
        else if (!saturate(slots))
            stage = "slots";
        else if (!ping())
            stage = "ipc";
        else if (!restored(baseline, pass != 0))
            stage = "resources";
        if (stage) {
            Text<96> text;
            line(text.append("FORK STRESS FAIL stage=")
                     .append(stage)
                     .append(" pass=")
                     .decimal(pass)
                     .c_str());
            return 1;
        }
        if (!pass)
            baseline = statistics(); // Warm lazy code, stack and service pages first.
    }
    Text<112> text;
    line(text.append("FORK STRESS PASS cpus=")
             .decimal(cpus)
             .append(" rounds=")
             .decimal(rounds)
             .append(" slots=")
             .decimal(slots)
             .c_str());
    return 0;
}
} // namespace forkstress
