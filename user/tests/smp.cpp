#include "affinity.hpp"
#include "bench/affinity.hpp"
#include "bench/array.hpp"
#include "client/console.hpp"
#include "protocol/echo.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;
constexpr unsigned iterations = 256;
u32 destroyed;

struct LocalTrace {
    u32 value;

    ~LocalTrace() { __atomic_fetch_add(&destroyed, 1, __ATOMIC_RELEASE); }
};

constinit thread_local volatile u64 marker = 0x11223344;
alignas(2 * page_size) constinit thread_local volatile u8 payload[page_size + 73]{};
thread_local LocalTrace trace{};

struct Group;

struct alignas(64) Lane {
    Group *group;
    u32 cpu;
    u32 progress;
    u64 tp;
    u64 ring;
};

struct Group {
    unsigned cpus;
    Mutex lock{};
    ConditionVariable arrived{}, go{};
    benchmark::Array<Lane> lanes{cpus};
    unsigned ready{}, counter{};
    bool started{}, failed{};
};

bool communicate(unsigned seed) {
    auto m = message(EchoOp::ping);
    m.args[0] = seed;
    auto response = request(service(Slot::echo), m);
    return response.status == Status::ok && response.message.args[0] == seed;
}

bool mappings(u32 tag) {
    auto memory = Mapping::allocate(3);
    if (!memory)
        return false;
    auto *base = memory->data<volatile u32>();
    base[0] = tag;
    auto snapshot = memory->snapshot();
    if (!snapshot)
        return false;
    auto *copy = snapshot->data<volatile u32>();
    copy[0] = ~tag;
    return base[0] == tag && copy[0] == ~tag &&
           protect_range(memory->address() + page_size, page_size, Access::none) == Status::ok;
}

i32 worker(void *argument) {
    auto &lane = *static_cast<Lane *>(argument);
    auto &g = *lane.group;
    const auto id = lane.cpu;
    lane.tp = thread_pointer();
    lane.ring = detail::address(current_rings().submissions);
    const auto valid = benchmark::pinned(id) &&
                       detail::address(__builtin_thread_pointer()) == lane.tp &&
                       detail::address(payload) % (2 * page_size) == 0 &&
                       !payload[page_size + 72] && marker == 0x11223344 && !trace.value;
    marker = 4000 + id;
    trace.value = 5000 + id;
    payload[page_size + 72] = u8(id + 1);
    {
        LockGuard guard(g.lock);
        g.failed |= !valid;
        ++g.ready;
        g.arrived.notify_one();
        g.go.wait(guard, [&] { return g.started; });
        if (g.failed)
            return 1;
    }

    // Every participant is pinned to a different CPU. A full lap needs a
    // user-space store from every peer. The normal path takes no syscall.
    auto &previous = g.lanes[(id + g.cpus - 1) % g.cpus];
    const auto deadline = clock_ms() + 5000;
    for (unsigned lap = 1; lap <= iterations; ++lap) {
        __atomic_store_n(&lane.progress, lap, __ATOMIC_RELEASE);
        unsigned spins = 0;
        while (__atomic_load_n(&previous.progress, __ATOMIC_ACQUIRE) < lap) {
            if (!(++spins % 65536) && clock_ms() > deadline)
                return 2;
        }
    }

    for (unsigned i = 0; i < iterations; ++i) {
        {
            LockGuard guard(g.lock);
            ++g.counter;
        }
        const auto tag = (id << 16) + i;
        if (!(i % 16) && !communicate(tag))
            return 3;
        if (!(i % 64) && !mappings(tag))
            return 4;
    }
    const auto other = (id + 1) % g.cpus;
    if (pin_cpu(other) != Status::ok || cpu() != other || thread_pointer() != lane.tp ||
        detail::address(current_rings().submissions) != lane.ring || marker != 4000 + id ||
        trace.value != 5000 + id || payload[page_size + 72] != id + 1)
        return 5;
    return communicate(id) ? 0 : 6;
}

bool worker_storage() {
    // Raw termination skips user destructors. Joining must still reclaim
    // storage, even when the worker populated both ends of its native TLS.
    const auto abandon = +[](void *address) -> i32 {
        const auto page = align_down(thread_pointer());
        *static_cast<u64 *>(address) = page;
        if (marker != 0x11223344 || payload[page_size + 72] ||
            protect_range(page, page_size, Access::read_write) != Status::denied)
            return 1;
        payload[page_size + 72] = 1;
        detail::invoke(abi::Call::thread_exit, 42);
        __builtin_trap();
    };
    auto reject = [&](u64 length, u64 alignment) {
        return as_status(detail::invoke(abi::Call::thread_create, detail::address(abandon), 0, 0, 0,
                                        length, alignment)) == Status::invalid;
    };
    if (!reject(~u64{page_size - 1}, page_size) || !reject(1, page_size) ||
        !reject(page_size, 3 * page_size))
        return false;
    u64 page{};
    Thread worker;
    return worker.start(abandon, &page) == Status::ok && worker.join() == 42 && page &&
           protect_range(page, page_size, Access::read_write) == Status::missing;
}

struct ExitProbe {
    u64 value;
    u64 id{};
    u32 done{};
    Mutex gate{};

    static i32 finish(void *arg) {
        auto &probe = *static_cast<ExitProbe *>(arg);

        struct Cleanup {
            u32 *done;

            ~Cleanup() { __atomic_store_n(done, 1, __ATOMIC_RELEASE); }
        };

        [[maybe_unused]] thread_local Cleanup cleanup{&probe.done};
        {
            LockGuard wait(probe.gate);
        }
        exit_thread(probe.value, 0);
    }

    [[noreturn]] static void enter(void *arg, abi::Submissions *sq, const abi::Completions *cq,
                                   u64 storage) {
        detail::run_thread(finish, arg, {sq, cq}, storage);
    }

    bool start(u64 flags = 0) {
        auto rc = detail::create_thread(detail::address(enter), detail::address(this), 0, flags);
        if (rc <= 0)
            return false;
        id = rc;
        return true;
    }

    bool collected() const {
        while (affinity(id))
            yield();
        return __atomic_load_n(&done, __ATOMIC_ACQUIRE) &&
               join_thread(id) == std::unexpected(Status::invalid) &&
               detach_thread(id) == Status::invalid;
    }
};

bool thread_results() {
    // Cover post-exit collection separately from concurrent join, detach and exit.
    static constinit ExitProbe complete{~u64{}}, dropped{0}, detached{1};
    if (!complete.start() || !dropped.start() || !detached.start(abi::thread_detached))
        return false;
    while (affinity(complete.id) || affinity(dropped.id))
        yield();
    if (join_thread(complete.id) != complete.value || detach_thread(dropped.id) != Status::ok ||
        !complete.collected() || !dropped.collected() || !detached.collected())
        return false;

    static constinit ExitProbe race{(u64{1} << 63) | 7};
    Thread joiner;
    {
        LockGuard hold(race.gate);
        if (!race.start() ||
            joiner.start(
                +[](void *arg) -> i32 {
                    auto &probe = *static_cast<ExitProbe *>(arg);
                    auto value = join_thread(probe.id);
                    if (value)
                        return *value == probe.value ? 1 : -1;
                    return value.error() == Status::invalid || value.error() == Status::busy ? 0
                                                                                             : -1;
                },
                &race) != Status::ok)
            return false;
    }
    const auto status = detach_thread(race.id);
    const auto joined = joiner.join();
    return race.collected() &&
           (status == Status::ok
                ? joined == 0
                : (status == Status::busy || status == Status::invalid) && joined == 1);
}

bool run_group(unsigned cpus) {
    Group group{cpus};
    benchmark::Array<Thread> workers(cpus);
    if (!group.lanes || !workers)
        return false;
    const auto before = __atomic_load_n(&destroyed, __ATOMIC_ACQUIRE);
    unsigned started = 0;
    for (; started < cpus; ++started) {
        auto &lane = group.lanes[started];
        lane.group = &group;
        lane.cpu = started;
        if (workers[started].start_on(worker, &lane, started) != Status::ok)
            break;
    }
    {
        LockGuard guard(group.lock);
        group.arrived.wait(guard, [&] { return group.ready == started; });
        group.failed |= started != cpus;
        group.started = true;
        group.go.notify_all();
    }
    bool success = !group.failed;
    for (unsigned i = 0; i < started; ++i) {
        const auto result = workers[i].join();
        if (!result || *result) {
            Text<80> text;
            line(text.append("worker cpu=")
                     .decimal(i)
                     .append(" code=")
                     .decimal(result ? *result : u32(-i32(result.error())))
                     .c_str());
            success = false;
        }
        const auto &lane = group.lanes[i];
        if (__atomic_load_n(&lane.progress, __ATOMIC_ACQUIRE) != iterations)
            success = false;
        for (unsigned j = 0; j < i; ++j)
            if (group.lanes[j].tp == lane.tp || group.lanes[j].ring == lane.ring)
                success = false;
    }
    return success && group.counter == iterations * cpus &&
           __atomic_load_n(&destroyed, __ATOMIC_ACQUIRE) == before + cpus && marker == 0x11223344 &&
           !payload[page_size + 72];
}

struct Spinner {
    u32 stop;
    u64 count;
};

i32 spin(void *ptr) {
    auto &s = *static_cast<Spinner *>(ptr);
    u64 count = 0;
    while (!__atomic_load_n(&s.stop, __ATOMIC_ACQUIRE))
        ++count;
    s.count = count;
    return 0;
}

bool preemption() {
    const benchmark::Affinity original;
    if (!original || set_affinity(1) != Status::ok)
        return false;
    ScopeExit restore{[&] { (void)original.apply(); }};
    if (cpu() != 0)
        return false;
    const auto before = statistics();
    const auto start0 = cpu_statistics(0), start1 = cpu_statistics(1);
    if (before.cpus != cpu_count() || !start0 || !start1 ||
        cpu_statistics(before.cpus) != std::unexpected(Status::invalid))
        return false;
    Spinner spinners[3]{};
    Thread threads[3];
    unsigned started = 0;
    for (; started < 3; ++started)
        if (threads[started].start_on(spin, &spinners[started], started % 2) != Status::ok)
            break;
    // CPU 0 must preempt two non-yielding threads to run this caller again.
    sleep_ms(50);
    for (auto &s : spinners)
        __atomic_store_n(&s.stop, 1, __ATOMIC_RELEASE);
    bool ok = started == 3;
    for (unsigned i = 0; i < started; ++i)
        if (!threads[i].join() || !spinners[i].count)
            ok = false;
    const auto end0 = cpu_statistics(0), end1 = cpu_statistics(1);
    const auto after = statistics();
    return ok && after.preemptions > before.preemptions && end0 && end1 &&
           end0->timer_irqs > start0->timer_irqs && end1->timer_irqs > start1->timer_irqs;
}
} // namespace

int app_main(const abi::Startup &info) {
    if (equal(info.arguments(), "affinity"))
        return affinity_test::run();
    const auto cpus = cpu_count();
    if (cpus < 2 || !preemption()) {
        line("FAIL preemption");
        return 1;
    }
    line("PASS preemption on CPU 0 and CPU 1");
    if (!thread_results() || !run_group(cpus) || !worker_storage()) {
        line("FAIL thread results, pinned workers or storage");
        return 2;
    }
    const unsigned rounds = equal(info.arguments(), "stress") ? 32 : 4;
    const auto before = statistics();
    for (unsigned i = 0; i < rounds; ++i)
        if (!run_group(cpus) || !worker_storage()) {
            line("FAIL SMP stress");
            return 3;
        }
    const auto after = statistics();
    if (after.threads != before.threads || after.handles != before.handles ||
        after.memory_objects != before.memory_objects || after.free_pages != before.free_pages) {
        line("FAIL SMP reclamation");
        return 4;
    }
    Text<152> output;
    output.append("SMP PASS cpus=")
        .decimal(cpus)
        .append(" rounds=")
        .decimal(rounds)
        .append(" increments=")
        .decimal(iterations * cpus * rounds)
        .append(" TLS destructors=")
        .decimal(destroyed);
    line(output.c_str());
    return 0;
}
