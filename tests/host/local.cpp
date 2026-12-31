#include "arch/x86_64/platform.hpp"
#include "sync.hpp"
#include "task/limits.hpp"
#include "task/identity.hpp"
#include "task/wait.hpp"
#include "sched/admission.hpp"
#include "sched/clock.hpp"
#include "sched/cpu.hpp"
#include "sched/words.hpp"
#include "index/deadlines.hpp"
#include "index/local.hpp"
#include "index/parking.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <latch>
#include <random>
#include <set>
#include <thread>

namespace kernel {
constinit Thread threads[max_threads]{};
constinit TaskLock scheduler_lock;

void sched::cooperate(sched::Cpu &) {}

constinit sched::Cpu sched::Cpu::owners_[arch::max_cpus]{};

unsigned arch::cpu() {
    return 0;
}

unsigned arch::cpu_count() {
    return 1;
}

[[noreturn]] void panic(const char *) {
    std::abort();
}
} // namespace kernel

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
    using kernel::sched::expires_at;
    static_assert(expires_at(9, 0) == 9 && expires_at(9, 1) == 10);
    static_assert(expires_at(1, xc::forever) == xc::forever);
    static_assert(expires_at(xc::forever - 8, 7) == xc::forever - 1);
    static_assert(expires_at(xc::forever - 8, 8) == xc::forever);
    static_assert(expires_at(xc::forever - 8, 9) == xc::forever);
    using kernel::TaskId;
    using xc::u64;
    constexpr unsigned count = 4097;
    DeadlineQueue queue;
    std::array<Deadline, count> items{};
    std::array<u64, count> times{}, ids{};
    times.fill(xc::forever);
    std::set<std::pair<u64, unsigned>> model;
    const auto check = [&] {
        if (model.empty()) {
            require(!queue.expired(xc::forever), "empty timer queue");
            return;
        }
        const auto [time, index] = *model.begin();
        if (time)
            require(!queue.expired(time - 1), "early expiration");
        require(queue.expired(time) == ids[index], "wrong earliest live timer");
    };
    const auto change = [&](unsigned index, u64 time) {
        if (times[index] != xc::forever) {
            queue.erase(items[index]);
            model.erase({times[index], index});
        }
        times[index] = time;
        if (time != xc::forever) {
            ids[index] = TaskId{ids[index]}.next(index * 104729);
            queue.arm(items[index], ids[index], time);
            model.emplace(time, index);
        }
        check();
    };
    // Try both directions, tied deadlines and sparse high directory IDs.
    for (unsigned i = count; i; --i)
        change(i - 1, 0);
    for (unsigned i = 0; i < count; ++i)
        change(i, xc::forever - i - 1);
    std::mt19937 random(0x5ac1);
    for (unsigned i = 0; i < 16 * count; ++i)
        change(random() % count, i % 3 ? random() % count : xc::forever);
    while (!model.empty())
        change(model.begin()->second, xc::forever);
}

void remote_timers() {
    using kernel::Phase;
    using kernel::TaskId;
    using xc::u64;
    constexpr unsigned count = 257, rounds = 16;
    DeadlineQueue old, next;
    std::array<Deadline, count> nodes{};
    kernel::WaitState state[count];
    std::barrier step(2);
    const auto original = [](unsigned i) { return TaskId{}.next(i); };
    const auto moved = [&](unsigned i) {
        return i % 2 ? original(i) : TaskId{original(i)}.next(i);
    };
    std::jthread sender([&] {
        for (unsigned round = 0; round < rounds; ++round) {
            step.arrive_and_wait();
            for (unsigned i = 0; i < count; ++i) {
                old.erase(nodes[i]);
                state[i] = Phase::scheduled;
                if (i % 3) {
                    next.arm(nodes[i], moved(i), round + i % 3);
                    state[i].publish(i % 3 == 1 ? Phase::word : Phase::sleep, 1, i);
                }
            }
            step.arrive_and_wait();
        }
    });
    for (unsigned round = 0; round < rounds; ++round) {
        for (unsigned i = 0; i < count; ++i) {
            old.arm(nodes[i], original(i), round);
            state[i].publish(Phase::event, 0);
        }
        const auto stale = old.expired(round);
        step.arrive_and_wait();
        for (unsigned n = 0; n < count; ++n) {
            const auto id = old.expired(round);
            const auto index = TaskId{id}.index();
            require(!id || (index < count && id == original(index)), "reused timer escaped");
            require(!next.expired(round), "migrated timer fired early");
        }
        step.arrive_and_wait();
        require(stale == original(0) && !state[0].read().armed_on(0) && !old.expired(xc::forever),
                "old queue retained a waiter");
        for (unsigned delay = 1; delay <= 2; ++delay) {
            for (unsigned i = delay; i < count; i += 3) {
                require(next.expired(round + delay) == moved(i), "lost generation on rearm");
                const auto wait = state[i].read();
                require(wait.armed_on(1), "timer lost its owner");
                if (delay == 1)
                    require(wait.reason == Phase::word && wait.bucket == i &&
                                wait.expiration() == xc::Status::timeout,
                            "address wait changed on migration");
                else
                    require(wait.reason == Phase::sleep && wait.expiration() == xc::Status::ok,
                            "sleep superseded a word wait");
                next.erase(nodes[i]);
                state[i] = Phase::scheduled;
            }
            require(!next.expired(round + delay), "extra expiry");
        }
        require(!next.expired(xc::forever), "timer survived reuse");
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

// Deliberately share a bucket across unrelated keys. A failed extension
// must leave the complete prefix linked and the next occupant untouched.
void word_waiters() {
    using namespace kernel;
    using namespace kernel::sched;
    [[clang::no_destroy]] static Process peers[3]{};
    static Thread nodes[6]{};
    WordBucket bucket;
    const Word shared{0x1000, 0x8000, true}, private_word{0x1000};
    const auto link = [&](unsigned index, unsigned owner, u64 va, u64 pa) {
        auto &t = nodes[index];
        t.process = &peers[owner];
        t.word_va = va;
        t.word_pa = pa;
        bucket.waiters.push(t);
    };
    link(0, 0, 0x3000, 0x8000);
    link(1, 1, 0x1000, 0);
    link(2, 1, 0x4000, 0x8000);
    link(3, 2, 0x5000, 0x9000);
    link(4, 2, 0x6000, 0x8000);
    link(5, 0, 0x1000, 0);
    unsigned probed = 0;
    unsigned woke = 0;
    const auto deliver = [&](Thread &t) {
        bucket.waiters.erase(t);
        woke |= 1u << (&t - nodes);
        // Publication can immediately recycle the old links.
        t.links.next = &nodes[3];
    };
    auto result = bucket.wake(
        shared, peers[0], 3,
        [&](Owner targets) {
            require(targets == Owner{peers[probed++]}, "shared wake missed an owner");
            return probed < 3;
        },
        deliver);
    require(!result && result.error() == Status::busy && !woke && bucket.waiters.first == nodes &&
                bucket.waiters.last == nodes + 5,
            "partial shared wake");
    result = bucket.wake(
        shared, peers[0], 2,
        [&](Owner targets) {
            require(targets == Owner{peers[0]} || targets == Owner{peers[1]},
                    "overextended shared wake");
            return true;
        },
        deliver);
    require(result && *result == 2 && woke == 5 && nodes[1].links.next == nodes + 3,
            "wrong shared prefix");
    result = bucket.wake(private_word, peers[0], 3, [](Owner) { return false; }, deliver);
    require(result && *result == 1 && woke == 37 && bucket.waiters.first == nodes + 1,
            "private collision escaped owner");
    result = bucket.wake(
        shared, peers[0], 1, [&](Owner targets) { return Owner{peers[2]} == targets; }, deliver);
    require(result && *result == 1 && woke == 53 && bucket.waiters.last == nodes + 3 &&
                nodes[3].links.previous == nodes + 1 && !nodes[3].links.next,
            "skipped shared alias or corrupted neighbors");
    bucket.waiters.erase(nodes[1]);
    bucket.waiters.erase(nodes[3]);
    require(!bucket.waiters.first && !bucket.waiters.last, "stale word queue");
}

// A blocks in IPC while waking C on this CPU. B was already queued
// ahead of C. A disjoint writer stops B after the handoff's initial
// change check. Replacement transfers A's credit directly to C.
void replacement() {
    using namespace kernel;
    using sched::Cpu;
    auto &cpu = Cpu::local();
    auto *caller = &threads[0];
    cpu.current = caller;
    cpu.arrive(2);
    cpu.enqueue(1);
    require(!cpu.changes.pending(), "unexpected initial control");
    require(cpu.changes.post(1), "control post");
    cpu.enqueue(2);
    require(!cpu.dispatch_after_wait() && !cpu.current && cpu.ready.count() == 2 &&
                cpu.switches.read() == 0 && Cpu::load_hint(0) == 2,
            "replacement passed pending control");
    cpu.changes.drain([&](unsigned slot) {
        require(slot == 1 && cpu.ready.erase(slot), "missing stopped assignment");
        cpu.depart();
    });
    require(cpu.dispatch_after_wait() == &threads[2] && cpu.switches.read() == 1 &&
                !cpu.ready.count() && Cpu::load_hint(0) == 1,
            "lost replacement after stop");
    cpu.current = nullptr;
    cpu.depart();
    require(!Cpu::load_hint(0), "stale replacement credit");
}

void bounded_admission() {
    using namespace kernel;
    auto &domain = scheduler_lock.domain;
    ProcessGate gates[3];
    const Owner caller{gates[0]}, target{gates[1]}, closed{gates[2]};
    const auto idle = [](bool) { require(false, "leaked participant"); };
    domain.mark(closed);
    domain.drain(idle);
    unsigned calls{};
    auto outcome = sched::participate(sched::Cpu::local(), caller, [&](auto &row) -> Result<> {
        require(row.contains(caller) && !row.contains(closed) && !row.contains(target) &&
                    !row.extend(closed) && row.extend(target),
                "unrelated closure or claim survived retry");
        if (++calls == 1)
            return std::unexpected(Status::busy);
        return {};
    });
    require(outcome && calls == 2, "failed to retry a busy exchange");
    auto refused = sched::participate(sched::Cpu::local(), closed, [&](auto &) -> Result<> {
        ++calls;
        return {};
    });
    require(refused == std::unexpected(Status::busy) && calls == 2, "entered a closed owner");
    domain.mark(all_owners);
    domain.drain(idle);
    domain.open();
}

void ordered_bucket() {
    using namespace kernel::sched;
    static_assert(sizeof(WordLock) <= sizeof(kernel::TicketLock));
    WordLock lock;
    BucketGuard first;
    require(first.try_acquire(lock), "initial word claim");
    std::latch queued(1), resume(1);
    unsigned sequence{};
    std::jthread waiter([&] {
        bool announced = false;
        BucketGuard ordered;
        ordered.acquire(lock, [&] {
            if (!announced) {
                announced = true;
                queued.count_down();
                resume.wait();
            }
        });
        require(sequence == 1, "word owner lost update");
        sequence = 2;
    });
    queued.wait();
    sequence = 1;
    first.reset();
    BucketGuard late;
    require(!late.try_acquire(lock), "late claim passed ordered word waiter");
    resume.count_down();
    waiter.join();
    require(late.try_acquire(lock) && sequence == 2, "word claim remained closed");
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
    remote_timers();
    word_waiters();
    bounded_admission();
    ordered_bucket();
    replacement();
    publication();
    parking();
    std::puts("CPU-local scheduler checks passed");
}
