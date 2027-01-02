#include "task/lock.hpp"
#include <array>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <cstdlib>
#include <latch>
#include <thread>
#include <type_traits>

namespace kernel {
thread_local std::latch *waiting{};

void task_wait() {
    if (waiting) {
        waiting->count_down();
        waiting = nullptr;
    }
    std::this_thread::yield();
}

[[noreturn]] void panic(const char *reason) {
    std::fprintf(stderr, "gate failure: %s\n", reason);
    std::abort();
}
} // namespace kernel

namespace {
using namespace kernel;

static_assert(!std::is_copy_constructible_v<Owners> && !std::is_default_constructible_v<Owners>);

void require(bool condition, const char *why) {
    if (!condition)
        panic(why);
}

// An operation on the far gate is delayed. First queue a writer there,
// then request the pair. Neither may obstruct the near gate or a third
// independent process. Repeat with a delayed exclusive owner.
void progress(bool writer) {
    ProcessGate cells[3];
    const Owner near{cells[0]}, far{cells[1]}, other{cells[2]};
    std::latch wait_reader(1), wait_pair(1);
    std::atomic<unsigned> finished{};
    std::jthread single, pair;
    {
        TaskGuard exclusive;
        if (writer)
            exclusive.acquire(far);
        Participation shared(writer ? Owner{} : far);
        require(bool(shared) != writer, "reader setup");
        single = std::jthread([&] {
            waiting = &wait_reader;
            TaskGuard lock(far);
            ++finished;
        });
        wait_reader.wait();
        require(!Participation(far), "reader bypassed queued writer");
        pair = std::jthread([&] {
            waiting = &wait_pair;
            TaskGuard lock;
            lock.acquire(near, far);
            require(lock.contains(near) && lock.contains(far), "unprotected pair");
            ++finished;
        });
        wait_pair.wait();
        for (auto owner : {near, other}) {
            {
                TaskGuard independent(owner);
                require(!Participation(owner), "reader crossed exclusive writer");
            }
            Participation reader(owner);
            require(bool(reader) && !reader.extend(far) && reader.owners().size() == 1,
                    "failed extension invalidated independent reader");
        }
        require(!finished, "writer crossed delayed owner");
    }
    pair.join();
    single.join();
    require(finished == 2 && Participation({near, far}), "owner leaked after drain");
}

// Existing readers overlap on both gates. The writer must close the
// complete set before waiting, including when two CPUs share a lane.
void overlapping_readers() {
    LocalReaders rows[2];
    ProcessGate cells[3]{{.local = &rows[0]}, {.local = &rows[1]}, {}};
    const Owner first{cells[0]}, second{cells[1]};
    std::jthread writer;
    std::latch queued(1);
    std::atomic<bool> done{};
    {
        Participation one(InitialOwners::local(first, 0));
        Participation two(InitialOwners::local(second, 0));
        Participation three(InitialOwners::local(first, LocalReaders::width));
        require(one && two && three, "overlapping readers rejected");
        writer = std::jthread([&] {
            waiting = &queued;
            TaskGuard lock;
            lock.acquire(second, first);
            done = true;
        });
        queued.wait();
        require(!Participation(second) && !Participation(InitialOwners::local(first, 1)),
                "late reader crossed a draining transaction");
        TaskGuard independent(Owner{cells[2]});
        require(!done, "writer ignored an active reader");
    }
    writer.join();
    require(done && rows[0].empty() && rows[1].empty(), "reader claim leak");
}

// Once a writer has joined a busy queue, later single-owner writers
// cannot overtake it indefinitely by keeping the queue nonempty.
void queued_pair() {
    ProcessGate cells[2];
    const Owner first{cells[0]}, second{cells[1]};
    TaskGuard held(second);
    std::latch queued(1), behind(1);
    bool finished{};
    std::jthread pair([&] {
        waiting = &queued;
        TaskGuard lock;
        lock.acquire(first, second);
        finished = true;
    });
    queued.wait();
    std::jthread follower([&] {
        waiting = &behind;
        TaskGuard single(second);
        require(finished, "queued pair lost its turn to a later writer");
    });
    behind.wait();
    held.reset();
}

void opposing_claims() {
    ProcessGate gates[3];
    const Owner a{gates[0]}, b{gates[1]}, c{gates[2]};
    constexpr unsigned workers = 6, rounds = 10000;
    unsigned value{};
    std::barrier start(workers);
    std::array<std::jthread, workers> group;
    for (unsigned i = 0; i < workers; ++i)
        group[i] = std::jthread([&, i] {
            start.arrive_and_wait();
            for (unsigned n = 0; n < rounds; ++n) {
                TaskGuard guard;
                if (i < 2)
                    guard.acquire(i ? a : b, i ? b : a);
                else if (i < 4)
                    guard.gather(c, [&](auto include) {
                        include(i & 1 ? a : b);
                        include(i & 1 ? b : a);
                        include(a);
                    });
                else {
                    Participation reader(a);
                    if (reader)
                        require(value <= 4 * rounds, "reader saw incomplete mutation");
                    continue;
                }
                require(guard.contains(a) && guard.contains(b), "missing writer claim");
                ++value;
            }
        });
    for (auto &worker : group)
        worker.join();
    require(value == 4 * rounds, "concurrent writers lost updates");
}

void replacement() {
    ProcessGate gates[3];
    const Owner source{gates[0]}, previous{gates[1]}, next{gates[2]};
    Owner target = previous;
    std::latch wait_pair(1);
    TaskGuard delayed(previous);
    std::jthread peer([&] {
        waiting = &wait_pair;
        TaskGuard transaction;
        unsigned scans{};
        transaction.gather(source, [&](auto include) {
            ++scans;
            include(target);
        });
        require(scans == 2 && transaction.contains(next) && !transaction.contains(previous),
                "missed a rebind or continued chasing stale discovery");
    });
    wait_pair.wait();
    {
        TaskGuard rebound(source);
        target = next;
    }
    delayed.reset();
}

void boundaries() {
    std::array<ProcessGate, abi::depth + 2> cells;
    {
        Participation reader(Owner{cells.front()});
        for (unsigned i = 1; i <= abi::depth; ++i)
            require(reader.extend(Owner{cells[i]}), "premature admission limit");
        require(reader.full() && reader.extend(Owner{cells.front()}) &&
                    !reader.extend(Owner{cells.back()}),
                "admission exceeded one submission ring");
    }
    TaskGuard all;
    const Owner primary{cells.front()};
    const auto &held = all.owners();
    unsigned scans{};
    all.gather(primary, [&](auto include) {
        ++scans;
        include({});
        include(primary);
        include(primary);
    });
    require(scans == 1 && held.size() == 1 && held.contains(primary),
            "rediscovered a covered owner");
    all.gather(Owner{cells.front()}, [&](auto include) {
        for (unsigned i = abi::depth; i; --i)
            include(Owner{cells[i]});
    });
    require(all.owners().size() == abi::depth + 1 && Participation(Owner{cells.back()}),
            "unrelated gate closed at capacity");
}
} // namespace

int main() {
    progress(false);
    progress(true);
    overlapping_readers();
    queued_pair();
    opposing_claims();
    replacement();
    boundaries();
    std::puts("Independent process gates passed");
}
