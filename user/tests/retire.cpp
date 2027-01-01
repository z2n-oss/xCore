#include "bench/affinity.hpp"
#include "client/console.hpp"
#include "protocol/echo.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;
constexpr u32 rounds = 12, turns = 3, per_worker = 2 * turns;
constexpr u64 timeout_ms = 5000;

bool pin(u32 core) {
    return pin_cpu(core) == Status::ok && cpu() == core;
}

Message ping(u64 pid, u64 tid, u32 sequence) {
    auto m = message(EchoOp::ping);
    m.args[0] = (u64(tid) << 32) | sequence;
    m.args[1] = ~m.args[0];
    m.args[2] = pid;
    m.args[3] = tid;
    return m;
}

struct Session {
    Handle port;
    u32 round, home, peer;
    u32 &gate;
    u64 previous{};

    u32 first(bool last) const { return (2 * round + unsigned(last)) * per_worker + 1; }

    bool fault() const { return round % 2; }

    i32 code() const { return i32(80 + round); }

    u32 generation() const { return 3 + round; }

    bool exchange(bool last) const {
        EventLoop loop;
        const auto tid = thread_id();
        const auto pid = environment().pid;
        for (u32 turn = 0; turn < turns; ++turn) {
            const auto sequence = first(last) + 2 * turn;
            const auto a = ping(pid, tid, sequence), b = ping(pid, tid, sequence + 1);
            Event event{};
            // The server withholds both replies until the second request.
            // Expiry must preserve the first request and its reply credit.
            if (cpu() != home || !loop.post(port, a.args[0], a) ||
                loop.wait(event, 1) != Status::timeout || !loop.post(port, b.args[0], b))
                return false;
            for (const auto *expected : {&a, &b}) {
                auto status = loop.wait(event, 1);
                if (status == Status::timeout)
                    status = loop.wait(event, timeout_ms);
                if (status != Status::ok || event.kind != Kind::response ||
                    event.status != Status::ok || event.cookie != expected->args[0] ||
                    !event.ticket() || event.memory || event.source ||
                    memcmp(&event.message, expected, sizeof(Message)))
                    return false;
            }
            if (loop.try_pop(event) || thread_id() != tid || cpu() != home)
                return false;
            // Replace a short event deadline locally, then leave it in
            // the old CPU's timer tree while sleeping on a different CPU.
            // The final turn exits with no intervening wait on this slot.
            if (turn + 1 < turns) {
                const auto target = turn ? peer : home;
                if (target != home && !pin(target))
                    return false;
                const auto start = clock_ms();
                if (detail::invoke(abi::Call::sleep, Deadline::after(6).absolute_ns()) ||
                    clock_ms() - start < 6 || cpu() != target || thread_id() != tid ||
                    (target != home && !pin(home)))
                    return false;
            }
        }
        return true;
    }

    // The peers are pinned to different CPUs. Keep the final event
    // deadline intact instead of replacing it with a timed word wait.
    void spin_until(u32 value) const {
        const auto deadline = clock_ms() + timeout_ms;
        while (__atomic_load_n(&gate, __ATOMIC_ACQUIRE) != value) {
            if (clock_ms() >= deadline)
                exit_process(12);
            asm volatile("pause" ::: "memory");
        }
    }

    static i32 stop(void *arg) {
        auto &s = *static_cast<Session *>(arg);
        const auto status = wait_word(s.gate, 0, timeout_ms);
        if ((status != Status::ok && status != Status::conflict) || cpu() != s.peer ||
            __atomic_load_n(&s.gate, __ATOMIC_ACQUIRE) != 1)
            exit_process(14);
        __atomic_store_n(&s.gate, 2, __ATOMIC_RELEASE);
        // Stay runnable on the other CPU until the last thread is about
        // to enter thread_exit. A user exception can stop the process
        // without first acquiring the VM lock used for stack removal.
        s.spin_until(s.generation());
        if (s.fault())
            asm volatile("ud2");
        exit_process(s.code());
    }

    static i32 worker(void *arg) {
        auto &s = *static_cast<Session *>(arg);
        const auto id = thread_id();
        if (s.previous && (s.previous == id || pin_cpu(s.home, s.previous) != Status::invalid ||
                           detail::invoke(abi::Call::join, s.previous) != i32(Status::invalid)))
            exit_process(16);
        if (!s.exchange(s.previous != 0))
            exit_process(17);
        if (!s.previous)
            return i32(id);
        __atomic_store_n(&s.gate, 1, __ATOMIC_RELEASE);
        if (wake_word(s.gate) < 0)
            exit_process(11);
        s.spin_until(2);
        // Split exit_thread at its last instruction before the syscall.
        // No TLS, allocator or destructor is used after this point.
        detail::teardown_thread();
        __atomic_store_n(&s.gate, s.generation(), __ATOMIC_RELEASE);
        detail::invoke(abi::Call::thread_exit, id);
        exit_process(18);
    }

    [[noreturn]] void child() {
        if (!pin(home))
            exit_process(19);
        Thread sibling, task;
        if (sibling.start_on(stop, this, peer) != Status::ok ||
            task.start(worker, this) != Status::ok)
            exit_process(20);
        const auto id = task.id();
        const auto status = task.join();
        if (!status || u32(*status) != u32(id))
            exit_process(21);
        previous = id;
        if (task.start(worker, this) != Status::ok)
            exit_process(22);
        const auto next = task.id();
        const auto result = task.join();
        // Either the stop wins or the joiner runs once more before it.
        if (!result || u32(*result) != u32(next))
            exit_process(23);
        sleep_ms(timeout_ms);
        exit_process(24);
    }

    bool serve(u64 pid, ReplyToken &stale) const {
        EventLoop loop;
        u64 old{};
        for (unsigned pass = 0; pass < 2; ++pass) {
            u64 tid{};
            ReplyToken held{};
            for (unsigned i = 0; i < per_worker; ++i) {
                Event event{};
                if (loop.wait(event, timeout_ms) != Status::ok || event.kind != Kind::request ||
                    event.status != Status::ok || event.source != pid || event.cookie ||
                    event.memory || !event.token() || cpu() != peer)
                    return false;
                if (!i)
                    tid = event.message.args[3];
                const auto expected = ping(pid, tid, first(pass != 0) + i);
                if (!tid || tid == old || memcmp(&event.message, &expected, sizeof(expected)) ||
                    (!i && stale && reply(stale) != Status::denied))
                    return false;
                // A wait also submits the SQ. Hold the first token locally.
                if (!(i % 2)) {
                    held = event.token();
                    continue;
                }
                const auto prior = ping(pid, tid, first(pass != 0) + i - 1);
                if (held == event.token() ||
                    loop.post_reply(held, Status::ok, prior) != Status::ok ||
                    loop.post_reply(event.token(), Status::ok, expected) != Status::ok ||
                    loop.flush() != Status::ok)
                    return false;
                stale = event.token();
            }
            old = tid;
        }
        Event extra{};
        return !loop.try_pop(extra);
    }
};

const char *run(UniqueHandle &listener, u32 cpus, u32 &round) {
    auto memory = create_memory(1);
    if (!memory)
        return "memory";
    auto share = Mapping::map(memory->get(), true);
    if (!share)
        return "mapping";
    memory->reset();
    auto &gate = *share->data<u32>();
    ReplyToken stale{};
    abi::Statistics baseline{};
    for (; round < rounds; ++round) {
        __atomic_store_n(&gate, 0, __ATOMIC_RELEASE);
        Session session{listener.get(), round, round % cpus, (round + 1) % cpus, gate};
        if (!pin(session.peer))
            return "affinity";
        const auto pid = fork_process();
        if (!pid)
            return "fork";
        if (!*pid)
            session.child();
        ScopeExit cleanup{[&] {
            listener.reset();
            (void)wait_process(*pid);
        }};
        if (!session.serve(*pid, stale))
            return "exchange";
        const auto result = wait_process(*pid);
        cleanup.release();
        if (!result || __atomic_load_n(&gate, __ATOMIC_ACQUIRE) != session.generation() ||
            result->code != (session.fault() ? -1 : session.code()) ||
            result->vector != (session.fault() ? 6 : -1) ||
            wait_process(*pid) != std::unexpected(Status::missing))
            return "stop";
        // wait_process precedes asynchronous observer reclamation.
        // The host compares exact idle counts after the program exits.
        if (round == 1)
            baseline = statistics();
    }
    const auto deadline = clock_ms() + timeout_ms;
    do {
        const auto now = statistics();
        if (now.processes == baseline.processes && now.threads == baseline.threads &&
            now.handles == baseline.handles && now.memory_objects == baseline.memory_objects &&
            now.in_flight == baseline.in_flight && now.free_pages >= baseline.free_pages)
            return nullptr;
        sleep_ms(1);
    } while (clock_ms() < deadline);
    return "resources";
}
} // namespace

int app_main(const abi::Startup &) {
    const benchmark::Affinity mask;
    const auto cpus = cpu_count();
    auto listener = create_channel();
    u32 finished{};
    Thread watchdog;
    auto expire = [](void *arg) -> i32 {
        auto &word = *static_cast<u32 *>(arg);
        (void)wait_word(word, 0, 6 * timeout_ms);
        if (!__atomic_load_n(&word, __ATOMIC_ACQUIRE))
            exit_process(125);
        return 0;
    };
    if (!mask || cpus < 2 || !listener || watchdog.start(expire, &finished) != Status::ok) {
        line("RETIRE FAIL stage=configuration");
        return 1;
    }
    ScopeExit restore{[&] {
        __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
        wake_word(finished);
        (void)mask.apply();
    }};
    u32 round{};
    Text<160> text;
    if (const auto *failure = run(*listener, cpus, round)) {
        line(text.append("RETIRE FAIL stage=")
                 .append(failure)
                 .append(" round=")
                 .decimal(round)
                 .c_str());
        return 1;
    }
    line(text.append("RETIRE PASS cpus=")
             .decimal(cpus)
             .append(" rounds=")
             .decimal(rounds)
             .append(" joins=")
             .decimal(rounds)
             .append(" stops=")
             .decimal(rounds)
             .append(" replies=")
             .decimal(rounds * 2 * per_worker)
             .c_str());
    return 0;
}
