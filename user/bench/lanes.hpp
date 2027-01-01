#pragma once
#include "affinity.hpp"
#include "client/console.hpp"

namespace benchmark {
using namespace services;
constexpr u64 watchdog_ms = 10000;

struct Team {
    struct alignas(64) Progress {
        u32 step{};
        u32 round{};
        const char *failure{};
    };

    u32 count;
    Array<Progress> peers{count};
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

    Array<Participant> participants(count);
    Array<Thread> helpers(count);
    if (!team.peers || !participants || !helpers) {
        line("WORKERS FAIL stage=workers");
        return false;
    }
    auto enter = [](void *argument) -> i32 {
        auto &p = *static_cast<Participant *>(argument);
        auto &lane = p.lane;
        if (!pinned(lane.id)) {
            lane.fail("affinity");
            return 1;
        }
        return lane.meet() && (*p.work)(lane) ? 0 : 1;
    };
    participants[0] = {{&team, 0}, &task};
    auto &main = participants[0].lane;
    for (u32 i = 1; i < count; ++i) {
        participants[i] = {{&team, i}, &task};
        if (helpers[i].start_on(enter, &participants[i], i) != Status::ok) {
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
        line(error.append("WORKERS FAIL stage=")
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
} // namespace benchmark
