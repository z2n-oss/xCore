#include "arch/x86_64/platform.hpp"
#include "sync.hpp"
#include "task/limits.hpp"
#include "task/wait.hpp"
#include "sched/clock.hpp"
#include "../../kernel/index/deadlines.hpp"
#include "../../kernel/index/local.hpp"
#include "../../kernel/index/parking.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <thread>

namespace {
using namespace kernel::index;
constexpr unsigned slots = kernel::max_threads;
constexpr unsigned cpus = kernel::arch::max_cpus;
static_assert(slots > 64 && cpus >= 2);

void require(bool condition, const char *why) {
    if (!condition) {
        std::fprintf(stderr, "local scheduler check failed: %s\n", why);
        std::abort();
    }
}

// Cross both counter boundaries with a real queued waiter. A contender
// using try_lock must not join the queue or skip the current ticket.
template <class Lock> void tickets() {
    using namespace kernel;
    Lock lock(contention::Group::scheduler, ~u32{} - 1);
    lock.lock([] {});
    unsigned counter{};
    std::atomic<bool> issued{};
    std::jthread queued([&] {
        lock.lock([&] { issued.store(true, std::memory_order_release); });
        xc::ScopeExit release{[&] { lock.unlock(); }};
        require(lock.busy(), "exclusive ticket after issue wrap");
        ++counter;
    });
    while (!issued.load(std::memory_order_acquire))
        std::this_thread::yield();
    if constexpr (requires { lock.try_lock(); })
        require(!lock.try_lock(), "skipped waiting ticket");
    lock.unlock();
    queued.join();
    require(counter == 1 && !lock.busy(), "serving wrap");
    if constexpr (requires { lock.try_lock(); }) {
        require(lock.try_lock(), "try after wrap");
        lock.unlock();
    }

    constexpr unsigned rounds = 1024;
    std::jthread contenders[4];
    for (auto &thread : contenders) {
        thread = std::jthread([&] {
            for (unsigned i = 0; i < rounds; ++i) {
                if constexpr (requires { lock.try_lock(); }) {
                    if (!lock.try_lock())
                        lock.lock([] { std::this_thread::yield(); });
                } else
                    lock.lock([] { std::this_thread::yield(); });
                xc::ScopeExit release{[&] { lock.unlock(); }};
                ++counter;
            }
        });
    }
    for (auto &thread : contenders)
        thread.join();
    require(counter == 1 + 4 * rounds && !lock.busy(), "lost ticket");
}

// Compare cancellation, rotation and migration with ordinary FIFO operations.
void queues() {
    LocalQueue<slots> ready[cpus];
    std::deque<unsigned> model[cpus];
    unsigned owner[slots];
    std::fill_n(owner, slots, cpus);
    const auto cancel = [&](unsigned slot) {
        auto &cpu = owner[slot];
        if (cpu == cpus)
            return;
        require(ready[cpu].erase(slot) && !ready[cpu].erase(slot), "cancel exactly once");
        require(std::erase(model[cpu], slot) == 1, "missing FIFO entry");
        cpu = cpus;
    };
    const auto move = [&](unsigned slot, unsigned cpu) {
        cancel(slot);
        require(ready[cpu].push(slot) && !ready[cpu].push(slot), "duplicate admission");
        model[cpu].push_back(slot);
        owner[slot] = cpu;
    };
    const auto check = [&] {
        for (unsigned cpu = 0; cpu < cpus; ++cpu) {
            auto copy = ready[cpu];
            require(copy.count() == model[cpu].size(), "FIFO count");
            for (unsigned slot = 0; slot < slots; ++slot)
                require(copy.contains(slot) == (owner[slot] == cpu), "wrong queue owner");
            for (auto slot : model[cpu])
                require(copy.first() == slot && copy.take() == slot, "FIFO order");
            require(!copy.count() && copy.first() == slots && copy.take() == slots, "empty FIFO");
        }
    };

    for (unsigned slot = 0; slot < slots; ++slot)
        move(slot, 0);
    check();
    std::minstd_rand random(0x58434f52);
    for (unsigned step = 0; step < 32768; ++step) {
        const unsigned cpu = random() % cpus;
        const unsigned slot = random() % slots;
        switch (random() % 4) {
        case 0:
            cancel(slot);
            break;
        case 1: {
            auto &queue = model[cpu];
            const auto head = ready[cpu].take();
            require(head == (queue.empty() ? slots : queue.front()), "pick");
            if (head < slots) {
                queue.pop_front();
                owner[head] = cpus;
                move(head, cpu);
            }
            break;
        }
        default:
            move(slot, cpu);
        }
        if (step % 128 == 0)
            check();
    }
    check();
    for (unsigned slot = 0; slot < slots; ++slot)
        cancel(slot);
    check();
}

void loads() {
    Pressure<slots> owner;
    Signals<slots> posted;
    require(!owner.depart() && !owner.hint(posted), "empty assignment underflow");
    for (unsigned i = 0; i < slots; ++i)
        require(posted.post(i), "fresh remote slot");
    require(owner.hint(posted) == slots && !owner.depart(), "departed unaccepted post");
    unsigned accepted = 0;
    posted.drain([&](unsigned) { ++accepted; });
    require(owner.arrive(accepted) && !owner.arrive(), "assignment overflow");
    require(owner.hint(posted) == slots, "lost assignment on admission");
    for (unsigned i = slots; i; --i)
        require(owner.depart() && owner.hint(posted) == i - 1, "wrong owner departure");
    require(!owner.depart(), "empty owner accepted departure");
}

void signals() {
    Signals<slots> changes;
    unsigned seen[slots]{};
    for (const auto slot : {0u, 63u, 64u, slots - 1})
        require(changes.post(slot) && !changes.post(slot), "coalescing");
    require(changes.pending(), "missing pending notification");
    unsigned removed = 0;
    changes.each([&](unsigned slot) {
        require(changes.erase(slot) && !changes.erase(slot), "cancel a pending slot");
        ++removed;
    });
    require(removed == 4 && !changes.pending(), "incomplete cancellation");
    for (const auto slot : {0u, 63u, 64u, slots - 1})
        require(changes.post(slot), "rearm cancelled slot");
    // Exchange has claimed each word before invoking the callback. A new
    // post for the same slot must survive even while that word is draining.
    const auto consume = [&](unsigned slot) {
        require(slot < slots, "padding bit");
        if (++seen[slot] == 1)
            require(changes.post(slot) && !changes.post(slot), "post during drain");
    };
    changes.drain(consume);
    changes.drain(consume);
    require(!changes.pending(), "incomplete drain");
    for (unsigned i = 0; i < slots; ++i) {
        const bool posted = i == 0 || i == 63 || i == 64 || i == slots - 1;
        require(seen[i] == (posted ? 2u : 0u), "lost or duplicated notification");
    }
}

void deadlines() {
    using kernel::Phase;
    using kernel::sched::expires_at;
    static_assert(expires_at(9, 0) == 9 && expires_at(9, 1) == 10);
    static_assert(expires_at(1, xc::forever) == xc::forever);
    static_assert(expires_at(xc::forever - 8, 7) == xc::forever - 1);
    static_assert(expires_at(xc::forever - 8, 8) == xc::forever);
    static_assert(expires_at(xc::forever - 8, 9) == xc::forever);
    kernel::WaitState state[slots];
    Deadlines<slots> timers[cpus];
    for (unsigned round = 0; round < 8 * cpus; ++round) {
        auto &old = timers[round % cpus];
        auto &next = timers[(round + 1) % cpus];
        const xc::u64 now = 4 * round;
        // A remote wake can leave the old CPU with a stale leaf. The
        // destination can already have armed, cancelled or replaced a wait.
        for (unsigned slot = 0; slot < slots; ++slot) {
            old.set(slot, now);
            state[slot].publish(Phase::event, round % cpus);
            state[slot] = Phase::scheduled;
            next.set(slot, now + 1);
            state[slot].publish(Phase::word, (round + 1) % cpus, slot);
            if (slot % 3 == 0) {
                next.erase(slot);
                state[slot] = Phase::unused;
            }
            if (slot % 3 == 1) {
                next.set(slot, now + 2);
                state[slot].publish(Phase::sleep, (round + 1) % cpus);
            }
        }
        for (unsigned slot = 0; slot < slots; ++slot) {
            require(old.expired(now) == slot, "stale leaf order");
            require(!state[slot].read().armed_on(round % cpus), "stale owner after migration");
            old.erase(slot);
            require(next.contains(slot) == (slot % 3 != 0), "cross-CPU timer cancellation");
        }
        require(!old.count() && next.expired(now) == slots, "early expiry");
        for (unsigned delay = 1; delay <= 2; ++delay) {
            for (unsigned slot = 3 - delay; slot < slots; slot += 3) {
                require(next.expired(now + delay) == slot, "cancelled or superseded wait");
                const auto wait = state[slot].read();
                require(wait.armed_on((round + 1) % cpus), "timer lost its owner");
                if (delay == 1)
                    require(wait.reason == Phase::word && wait.bucket == slot &&
                                wait.expiration() == xc::Status::timeout,
                            "address wait changed on migration");
                else
                    require(wait.reason == Phase::sleep && wait.expiration() == xc::Status::ok,
                            "sleep superseded a word wait");
                next.erase(slot);
            }
            require(next.expired(now + delay) == slots, "extra expiry");
        }
        require(!next.count() && next.earliest() == ~xc::u64{}, "timer survived reuse");
        require(next.expired(xc::forever) == slots, "sentinel generated a phantom expiry");
    }
}

using Payload = std::array<xc::u64, 24>;

Payload payload(unsigned generation, unsigned producer, unsigned slot) {
    const auto tag = (xc::u64(generation) << 32) | (producer << 16) | slot;
    Payload data;
    for (unsigned i = 0; i < data.size(); ++i)
        data[i] = tag ^ (0x9e3779b97f4a7c15ull * (i + 1));
    return data;
}

void parking() {
    constexpr unsigned owners = 2, senders = 4, first = 62, rounds = 1536;
    constexpr unsigned control = owners + senders;
    static_assert(first + senders <= slots && cpus > control + 1);
    constexpr unsigned unrelated = 1u << (cpus - 1);
    Parking<cpus> placement;
    require(placement.park(cpus - 1, [] { return true; }), "unrelated park");
    for (unsigned cpu = 0; cpu < owners; ++cpu) {
        require(placement.park(cpu, [] { return true; }), "initial park");
        placement.activate(cpu);
    }
    require(placement.idle() == unrelated, "control path changed a parked peer");

    Signals<slots> posted[owners];
    Pressure<slots> pressure[owners];
    unsigned wakes[senders]{};
    Payload messages[senders];
    std::barrier phase(control + 1);
    std::array<std::jthread, control + 1> workers;
    for (unsigned cpu = 0; cpu < workers.size(); ++cpu) {
        workers[cpu] = std::jthread([&, cpu] {
            LocalQueue<slots> ready;
            const auto mask = 1u << cpu;
            for (unsigned round = 0; round < rounds; ++round) {
                // The ordinary scheduling path can now overlap a peer's
                // final rescan even while holding scheduler state.
                if (cpu == control) {
                    phase.arrive_and_wait();
                    for (unsigned i = 0; i < owners; ++i)
                        require(pressure[i].hint(posted[i]) <= slots, "unbounded placement hint");
                    require(placement.park(cpu, [] { return true; }), "control park");
                    require(placement.idle() & mask, "lost unrelated park");
                    placement.activate(cpu);
                    phase.arrive_and_wait();
                    require(!(placement.idle() & mask), "restored a cleared idle bit");
                    phase.arrive_and_wait();
                    continue;
                }
                // Two senders per owner, one on either side of slot 64.
                // Every slot changes owner on the next handoff.
                const auto target = [&](unsigned sender) { return (round + sender) % owners; };
                if (cpu >= owners) {
                    const auto sender = cpu - owners;
                    const auto slot = first + sender;
                    const auto dest = target(sender);
                    phase.arrive_and_wait();
                    messages[sender] = payload(round, cpu, slot);
                    require(posted[dest].post(slot), "duplicate handoff");
                    wakes[sender] = placement.claim(dest);
                    phase.arrive_and_wait();
                    phase.arrive_and_wait();
                    continue;
                }

                const auto admit = [&] {
                    const auto before = ready.count();
                    posted[cpu].drain([&](unsigned slot) {
                        const auto sender = slot - first;
                        require(sender < senders && target(sender) == cpu && ready.push(slot),
                                "wrong owner or duplicate slot");
                        require(messages[sender] == payload(round, sender + owners, slot),
                                "incomplete handoff");
                    });
                    require(pressure[cpu].arrive(ready.count() - before), "admission overflow");
                };
                const auto park = [&] {
                    (void)placement.park(cpu, [&] {
                        admit();
                        return !ready.count();
                    });
                };

                // Force both orders, then race the sender with the same
                // initial drain and final rescan as a remote transfer.
                const auto order = round % 3;
                if (order == 0)
                    park();
                phase.arrive_and_wait();
                if (order == 2) {
                    admit();
                    if (!ready.count())
                        park();
                }
                phase.arrive_and_wait();
                if (order == 1)
                    park();

                unsigned notifications = 0;
                for (unsigned i = 0; i < senders; ++i) {
                    require(!wakes[i] || wakes[i] == (1u << target(i)), "wrong wake target");
                    notifications += wakes[i] == mask;
                }
                // A wake and a successful rescan can both win. A CPU
                // that would halt with an empty FIFO must have a wake.
                require(notifications <= 1 && (ready.count() || notifications),
                        "lost or extra IPI");
                require(order != 0 || notifications == 1, "parked owner missed wake");
                require(order != 1 || !notifications, "wake before park");
                require((placement.idle() & (mask | unrelated)) == unrelated, "stale idle bit");
                require(pressure[cpu].hint(posted[cpu]) == senders / owners, "wrong total");
                admit();
                require(ready.count() == senders / owners && !posted[cpu].pending(),
                        "missing handoff");
                while (ready.count()) {
                    require(ready.take() != slots, "undispatched handoff");
                    require(pressure[cpu].depart(), "departure underflow");
                }
                require(!pressure[cpu].hint(posted[cpu]), "stale assignment");
                phase.arrive_and_wait();
            }
        });
    }
}

void publication() {
    constexpr unsigned producers = 8, rounds = 256;
    Signals<slots> posted, changes;
    LocalQueue<slots> ready;
    Payload messages[slots];
    std::barrier boundary(producers + 1);
    std::atomic<unsigned> finished{};
    unsigned fresh[producers]{};
    {
        std::array<std::jthread, producers> senders;
        for (unsigned id = 0; id < producers; ++id) {
            senders[id] = std::jthread([&, id] {
                for (unsigned round = 0; round < rounds; ++round) {
                    boundary.arrive_and_wait();
                    // Rotate the sender of every slot on each reuse.
                    for (unsigned slot = (id + round) % producers; slot < slots;
                         slot += producers) {
                        messages[slot] = payload(round, id, slot);
                        require(posted.post(slot), "slot reused before consumption");
                    }
                    fresh[id] += changes.post(63);
                    fresh[id] += changes.post(64);
                    finished.fetch_add(1, std::memory_order_relaxed);
                    boundary.arrive_and_wait();
                }
            });
        }

        for (unsigned round = 0; round < rounds; ++round) {
            const auto admit = [&](unsigned slot) {
                require(slot < slots && ready.push(slot), "duplicate remote assignment");
                const auto id = (slot + producers - round % producers) % producers;
                require(messages[slot] == payload(round, id, slot), "partial or stale payload");
            };
            finished.store(0, std::memory_order_relaxed);
            boundary.arrive_and_wait();
            // The relaxed counter only bounds the drain loop. Publication
            // of ordinary payload bytes depends on Signals itself.
            while (finished.load(std::memory_order_relaxed) != producers) {
                posted.drain(admit);
                std::this_thread::yield();
            }
            posted.drain(admit);
            boundary.arrive_and_wait();
            // A racing post can belong to the next drain. Every sender
            // is now done and must wait for us before recycling its slots.
            posted.drain(admit);
            require(!posted.pending() && ready.count() == slots, "lost remote assignment");
            changes.drain([&](unsigned slot) {
                require((slot == 63 || slot == 64) && ready.erase(slot), "change before admission");
            });
            require(!changes.pending() && ready.count() == slots - 2, "missed coalesced change");
            for (unsigned n = 0; n < slots - 2; ++n) {
                const auto slot = ready.take();
                require(slot < slots && slot != 63 && slot != 64, "dispatched a cancelled slot");
            }
            require(!ready.count() && ready.take() == slots, "stale assignment");
        }
    }
    unsigned total = 0;
    for (auto count : fresh)
        total += count;
    require(total == 2 * rounds, "multiple senders claimed one change");
}
} // namespace

int main() {
    tickets<kernel::TicketLock>();
    tickets<kernel::BlockingLock>();
    queues();
    loads();
    signals();
    deadlines();
    publication();
    parking();
    std::puts("CPU-local scheduler checks passed");
}
