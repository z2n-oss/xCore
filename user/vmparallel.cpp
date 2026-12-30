#include "protocol.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;
constexpr u32 rounds = 16;
constexpr u32 wave = 4;
constexpr u64 watchdog_ms = 10000;

struct Team {
    struct alignas(64) Progress {
        u32 step{};
        u32 round{};
        const char *failure{};
    };

    u32 count;
    Progress peers[abi::max_cpus]{};
    u32 failed{};

    u32 failure() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }
};

struct Lane {
    Team *team{};
    u32 id{}, round{}, step{};

    bool fail(const char *reason) const {
        auto &mine = team->peers[id];
        mine.round = round;
        mine.failure = reason;
        u32 clear = 0;
        __atomic_compare_exchange_n(&team->failed, &clear, id + 1, false, __ATOMIC_RELEASE,
                                    __ATOMIC_RELAXED);
        return false;
    }

    bool meet() {
        // A blocking wait could discard the translation under test. Each
        // pinned participant publishes its own increasing phase in user mode.
        __atomic_store_n(&team->peers[id].step, ++step, __ATOMIC_RELEASE);
        u64 deadline = 0;
        for (u32 i = 0; i < team->count; ++i) {
            unsigned spins = 0;
            while (__atomic_load_n(&team->peers[i].step, __ATOMIC_ACQUIRE) < step) {
                if (team->failure())
                    return false;
                asm volatile("pause" ::: "memory");
                if (++spins % 32768 == 0) {
                    if (!deadline)
                        deadline = clock_ms() + watchdog_ms;
                    else if (clock_ms() >= deadline)
                        return fail("barrier");
                }
            }
        }
        return !team->failure();
    }
};

template <class Task> bool together(u32 count, Task task) {
    Team team{count};

    struct Participant {
        Lane lane;
        Task *work;
    };

    Participant participants[abi::max_cpus]{};
    Thread helpers[abi::max_cpus];
    auto enter = [](void *argument) -> i32 {
        auto &p = *static_cast<Participant *>(argument);
        auto &lane = p.lane;
        if (cpu() != lane.id || affinity() != (1ull << lane.id)) {
            lane.fail("affinity");
            return 1;
        }
        return lane.meet() && (*p.work)(lane) ? 0 : 1;
    };
    participants[0] = {{&team, 0}, &task};
    auto &main = participants[0].lane;
    for (u32 i = 1; i < count; ++i) {
        participants[i] = {{&team, i}, &task};
        if (helpers[i].start(enter, &participants[i], 1ull << i) != Status::ok) {
            main.fail("start");
            break;
        }
    }
    if (!team.failure())
        enter(&participants[0]);
    for (u32 i = 1; i < count && helpers[i].id(); ++i) {
        auto joined = helpers[i].join();
        if ((!joined || *joined) && !team.failure())
            main.fail("join");
    }
    if (const auto failed = team.failure()) {
        auto &peer = team.peers[failed - 1];
        Text<112> error;
        line(error.append("VMPARALLEL FAIL stage=")
                 .append(peer.failure)
                 .append(" cpu=")
                 .decimal(failed - 1)
                 .append(" round=")
                 .decimal(peer.round)
                 .c_str());
        return false;
    }
    return true;
}

// Up to eight simultaneous creators and eight short-lived threads. The
// thread ID ties the completion to its own stack, mapping and join slot.
bool churn(u32 id) {
    Thread thread;
    auto job = [](void *) -> i32 {
        auto page = Mapping::allocate(1);
        if (!page || *page->data<volatile u32>())
            return 0;
        const auto tid = thread_id();
        *page->data<volatile u32>() = tid;
        auto copy = page->snapshot();
        if (!copy)
            return 0;
        *copy->data<volatile u32>() = ~tid;
        return *page->data<volatile u32>() == tid && *copy->data<volatile u32>() == ~tid ? i32(tid)
                                                                                         : 0;
    };
    if (thread.start(job, nullptr, 1ull << id) != Status::ok)
        return false;
    const auto tid = thread.id();
    auto result = thread.join();
    return result && u32(*result) == tid;
}

constexpr usize stride = 64 / sizeof(u64);
static_assert(abi::max_cpus * stride * sizeof(u64) <= page_size);

u64 tag(u32 round, u32 id, u32 phase) {
    return 0xface000000000000ull | (u64(round) << 32) | (u64(id) << 16) | phase;
}

bool exercise(u32 cpus) {
    auto page = Mapping::allocate(1);
    auto object = create_memory(2);
    if (!page || !object) {
        line("VMPARALLEL FAIL stage=allocate");
        return false;
    }
    auto anchors = Mapping::map(object->get(), true);
    auto view = Mapping::create({.length = page_size, .memory = object->get()});
    if (!anchors || !view) {
        line("VMPARALLEL FAIL stage=map");
        return false;
    }
    const auto address = view->address();
    auto *source = page->data<volatile u64>();
    auto *frames = anchors->data<volatile u64>();
    Mapping frozen;
    return together(cpus, [&](Lane &lane) {
        const auto id = lane.id;
        const auto slot = id * stride;
        for (auto &r = lane.round; r < rounds; ++r) {
            const auto owner = r % cpus;
            const auto writer = (owner + 1) % cpus;
            // Each core starts with a writable translation. No other core
            // touches its cache line until every store has been published.
            source[slot] = tag(r, id, 1);
            if (!lane.meet())
                return false;
            if (id == owner) {
                auto copy = page->snapshot();
                if (!copy)
                    return lane.fail("snapshot");
                frozen = std::move(*copy);
            }
            if (!lane.meet())
                return false;
            auto *old = frozen.data<volatile u64>();
            if (source[slot] != tag(r, id, 1) || old[slot] != tag(r, id, 1))
                return lane.fail("before-cow");
            if (!lane.meet())
                return false;
            if (id == writer)
                source[slot] = tag(r, id, 2);
            if (!lane.meet())
                return false;
            for (u32 i = 0; i < cpus; ++i)
                if (source[i * stride] != tag(r, i, i == writer ? 2 : 1) ||
                    old[i * stride] != tag(r, i, 1))
                    return lane.fail("cow");
            if (!lane.meet())
                return false;
            if (id == owner && frozen.unmap() != Status::ok)
                return lane.fail("release");
            if (!lane.meet())
                return false;

            // Both backing frames stay live, so frame recycling cannot
            // disguise a stale translation after the fixed-address remap.
            const usize next = (r + 1) % 2;
            auto *before = frames + (1 - next) * (page_size / sizeof(u64));
            auto *after = frames + next * (page_size / sizeof(u64));
            after[slot] = tag(r, id, 4);
            view->data<volatile u64>()[slot] = tag(r, id, 3);
            if (!lane.meet())
                return false;
            if (id == owner) {
                if (view->unmap() != Status::ok)
                    return lane.fail("unmap");
                auto replacement = Mapping::create({.length = page_size,
                                                    .address = address,
                                                    .offset = next * page_size,
                                                    .memory = object->get()});
                if (!replacement || replacement->address() != address ||
                    replacement->data<volatile u64>()[slot] != tag(r, id, 4))
                    return lane.fail("remap");
                *view = std::move(*replacement);
            }
            if (!lane.meet())
                return false;
            auto *current = view->data<volatile u64>();
            if (current[slot] != tag(r, id, 4))
                return lane.fail("stale-read");
            current[slot] = tag(r, id, 5);
            if (!lane.meet())
                return false;
            for (u32 i = 0; i < cpus; ++i)
                if (before[i * stride] != tag(r, i, 3) || after[i * stride] != tag(r, i, 5) ||
                    current[i * stride] != tag(r, i, 5))
                    return lane.fail("stale-write");
            if (!lane.meet())
                return false;
            if ((r + 1) % wave == 0) {
                if (!churn(id))
                    return lane.fail("churn");
                if (!lane.meet())
                    return false;
            }
        }
        return true;
    });
}

bool revoke() {
    auto object = create_memory(1);
    if (!object)
        return false;
    auto shared = Mapping::map(object->get(), true);
    if (!shared)
        return false;
    auto *marker = shared->data<u32>();
    __atomic_store_n(marker, 0, __ATOMIC_RELEASE);
    auto child = fork_process();
    if (!child)
        return false;
    if (!*child) {
        auto page = Mapping::allocate(1);
        if (page)
            together(2, [&](Lane &lane) {
                auto *word = page->data<volatile u64>();
                if (lane.id)
                    *word = 1;
                if (!lane.meet())
                    return false;
                if (!lane.id && (*word != 1 || page->protect(Access::read) != Status::ok))
                    return lane.fail("protect");
                if (!lane.meet())
                    return false;
                if (lane.id) {
                    // A fault during setup must never count as a pass.
                    __atomic_store_n(marker, 1, __ATOMIC_RELEASE);
                    asm volatile("movq $2, (%0)" : : "r"(word) : "memory");
                    __atomic_store_n(marker, 2, __ATOMIC_RELEASE);
                    return lane.fail("stale-permission");
                }
                return lane.meet();
            });
        exit_process(1);
    }
    auto result = wait_process(*child);
    return result && result->vector == 14 && result->code == -1 &&
           __atomic_load_n(marker, __ATOMIC_ACQUIRE) == 1;
}
} // namespace

int app_main(const abi::Startup &) {
    const auto cpus = statistics().cpus;
    const auto mask = affinity();
    if (cpus < 2 || cpus > abi::max_cpus || !mask || set_affinity(1) != Status::ok) {
        line("VMPARALLEL FAIL stage=setup");
        return 1;
    }
    ScopeExit restore{[&] { (void)set_affinity(mask); }};
    if (!exercise(cpus))
        return 1;
    if (!revoke()) {
        line("VMPARALLEL FAIL stage=revocation");
        return 1;
    }
    Text<128> text;
    line(text.append("VMPARALLEL PASS cpus=")
             .decimal(cpus)
             .append(" rounds=")
             .decimal(rounds)
             .append(" threads=")
             .decimal(cpus * (rounds / wave))
             .append(" revoke=14")
             .c_str());
    return 0;
}
