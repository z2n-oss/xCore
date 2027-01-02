#include "arch/x86_64/platform.hpp"
#include "sync.hpp"
#include "fixture_process.hpp"
#include "task/identity.hpp"
#include "task/wait.hpp"
#include "sched/admission.hpp"
#include "sched/clock.hpp"
#include "arch/x86_64/kvm_clock.hpp"
#include "arch/x86_64/alarm.hpp"
#include "sched/cpu.hpp"
#include "sched/words.hpp"
#include "index/deadlines.hpp"
#include "index/local.hpp"
#include "index/parking.hpp"
#include "index/word_queues.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <latch>
#include <memory>
#include <random>
#include <set>
#include <thread>
#include <vector>

namespace kernel {
constinit Thread threads[3]{};

void task_wait() {
    std::this_thread::yield();
}

void sched::cooperate(sched::Cpu &) {}

void vm::release(u64) {
    panic("unexpected frame in scheduler fixture");
}

std::atomic<unsigned> word_frames;
std::atomic<bool> fail_word_frame;

u64 vm::metadata_frame() {
    if (fail_word_frame.load())
        return 0;
    void *data = std::aligned_alloc(page_size, page_size);
    if (!data)
        return 0;
    word_frames.fetch_add(1);
    return reinterpret_cast<u64>(data) - boot::direct_base;
}

void vm::release_metadata(u64 pa) {
    if (!pa || !word_frames.fetch_sub(1))
        panic("unexpected wait metadata");
    std::free(vm::direct(pa));
}

constinit arch::PerCpu<sched::Cpu> sched::Cpu::owners_;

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
constexpr unsigned slots = 97;
constexpr unsigned cpus = 8;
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
    Lock lock(contention::Group::process, ~u32{} - 1);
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

struct Node {
    Links<Node> links, control;
};

using Controls = Changes<Node, &Node::control>;
constexpr unsigned queue_items = 521;

// Compare cancellation, rotation and migration with ordinary FIFO operations.
// Intrusive links belong to exactly one owner. Inspect a FIFO by rotating it.
void queues() {
    Node nodes[queue_items];
    LocalQueue<Node> ready[cpus];
    std::deque<unsigned> model[cpus];
    unsigned owner[queue_items];
    std::fill_n(owner, queue_items, cpus);
    const auto cancel = [&](unsigned slot) {
        auto &cpu = owner[slot];
        if (cpu == cpus)
            return;
        auto &node = nodes[slot];
        require(ready[cpu].erase(node) && !ready[cpu].erase(node), "cancel exactly once");
        require(std::erase(model[cpu], slot) == 1, "missing FIFO entry");
        cpu = cpus;
    };
    const auto move = [&](unsigned slot, unsigned cpu) {
        cancel(slot);
        auto &node = nodes[slot];
        require(ready[cpu].push(node) && !ready[cpu].push(node), "duplicate admission");
        model[cpu].push_back(slot);
        owner[slot] = cpu;
    };
    const auto check = [&] {
        for (unsigned cpu = 0; cpu < cpus; ++cpu) {
            auto &queue = ready[cpu];
            require(queue.count() == model[cpu].size(), "FIFO count");
            for (auto slot : model[cpu]) {
                auto &node = nodes[slot];
                require(owner[slot] == cpu && queue.contains(node), "wrong queue owner");
                require(queue.first() == &node && queue.take() == &node, "FIFO order");
                require(!queue.contains(node) && queue.push(node), "rotation");
            }
            if (model[cpu].empty())
                require(!queue.first() && !queue.take(), "empty FIFO");
        }
    };

    for (unsigned slot = 0; slot < queue_items; ++slot)
        move(slot, 0);
    check();
    std::minstd_rand random(0x58434f52);
    for (unsigned step = 0; step < 32768; ++step) {
        const unsigned cpu = random() % cpus;
        const unsigned slot = random() % queue_items;
        switch (random() % 4) {
        case 0:
            cancel(slot);
            break;
        case 1: {
            auto &queue = model[cpu];
            auto *head = ready[cpu].take();
            require(head == (queue.empty() ? nullptr : &nodes[queue.front()]), "pick");
            if (head) {
                queue.pop_front();
                const auto index = unsigned(head - nodes);
                owner[index] = cpus;
                move(index, cpu);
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
    for (unsigned slot = 0; slot < queue_items; ++slot)
        cancel(slot);
    check();
}

void loads() {
    constexpr unsigned total = 65537;
    auto nodes = std::make_unique<Node[]>(total);
    Pressure owner, full;
    Inbox<Node> posted;
    LocalQueue<Node> ready;
    require(!owner.depart() && !owner.hint(posted), "empty assignment underflow");
    require(full.arrive(~xc::u32{}) && !full.arrive(), "assignment overflow");
    for (unsigned i = total; i; --i)
        require(posted.post(nodes[i - 1]) && !posted.post(nodes[i - 1]), "fresh remote post");
    require(owner.hint(posted) == total && !owner.depart(), "departed unaccepted post");
    require(full.hint(posted) == xc::u64(~xc::u32{}) + total, "pressure hint overflow");
    const auto accepted = posted.drain(ready);
    require(accepted == total && !posted.pending() && owner.arrive(accepted), "admission");
    require(owner.hint(posted) == total && ready.count() == total, "lost assignment on admission");
    for (unsigned i = total; i; --i) {
        require(ready.take() == &nodes[i - 1], "remote FIFO order");
        require(owner.depart() && owner.hint(posted) == i - 1, "wrong owner departure");
    }
    require(!ready.take() && !owner.depart(), "empty owner accepted departure");
}

// Control links stay independent of the remote and local assignment.
// The ordered owner removes one request before dropping its writer guard.
void controls() {
    Node nodes[4];
    List<Node> waiting;
    Inbox<Node> posted;
    LocalQueue<Node> ready;
    Controls changes;
    for (auto &node : nodes)
        waiting.push(node);
    while (auto *node = waiting.first) {
        waiting.erase(*node);
        require(posted.post(*node), "post linked waiter");
        require(changes.post(*node) && !changes.post(*node), "duplicate control");
        if (node == &nodes[1])
            require(posted.drain(ready) == 2, "early admission");
    }
    require(changes.pending() && posted.pending(), "missed pending control");
    require(posted.drain(ready) == 2 && ready.count() == 4, "failed to splice two batches");
    auto *current = ready.take();
    require(current == &nodes[0] && changes.erase(*current) && !changes.erase(*current),
            "current control survived migration");
    auto *stopped = changes.take();
    require(stopped == &nodes[1] && ready.erase(*stopped), "stop lost ready assignment");
    // Reuse the released node immediately, before processing older requests.
    *stopped = {};
    require(posted.post(*stopped) && changes.post(*stopped), "recycled assignment");
    require(changes.erase(nodes[3]) && changes.take() == &nodes[2], "mid-list withdrawal");
    require(posted.drain(ready) == 1 && changes.take() == stopped && !changes.pending(),
            "missed reissued request");
    require(ready.take() == &nodes[2] && ready.take() == &nodes[3] && ready.take() == stopped &&
                !ready.take() && !changes.take(),
            "control changed ready order");
}

void deadlines() {
    constexpr kernel::arch::kvm::Counter ref{1ull << 31, 1000, 2000};
    static_assert(ref.agrees({ref.scale, 1200, 2100}));
    static_assert(ref.agrees({ref.scale, 800, 1899}));
    static_assert(!ref.agrees({ref.scale, 800, 1902}));
    static_assert(!ref.agrees({ref.scale, 1001, 1999}));
    static_assert(!ref.agrees({ref.scale + 1, 1000, 2000}));
    static_assert(!kernel::arch::kvm::Counter{}.agrees({}));
    using kernel::arch::alarm::countdown;
    using kernel::arch::alarm::counter_target;
    using Wide = unsigned __int128;
    for (xc::u64 scale : {1ULL, 0x620a0a0aULL, 1ULL << 32, 5ULL << 32}) {
        for (xc::u64 time : {1ULL, 7ULL, 1ULL << 32, 1ULL << 53, ~0ULL}) {
            const auto exact = ((Wide{time} << 32) + scale - 1) / scale + 37;
            require(counter_target(37, time, scale) == (exact > xc::forever ? xc::forever : exact),
                    "absolute counter conversion");
        }
    }
    static_assert(countdown(0, 3, 5) == 1 && countdown(2, 3, 5) == 2 &&
                  countdown(xc::forever, 3, 5) == ~0u);
    using xc::monotonic::after;
    using xc::monotonic::milliseconds;
    constexpr auto ms = xc::monotonic::ms;
    static_assert(after(9, 0) == 9 && after(9, ms) == 9 + ms);
    static_assert(after(1, milliseconds(xc::forever)) == xc::forever);
    static_assert(after(xc::forever - ms - 1, ms) == xc::forever - 1);
    static_assert(after(xc::forever - ms, ms) == xc::forever);
    static_assert(after(xc::forever - ms + 1, ms) == xc::forever);
    static_assert(after(0, 0, 5 * ms) == 0);
    static_assert(after(ms, 5 * ms, 5 * ms) == 11 * ms);
    static_assert(after(ms, 5 * ms, 0) == 6 * ms);
    static_assert(after(xc::forever - ms, ms - 1, 5 * ms) == xc::forever);
    constexpr xc::abi::Clock wrap{.uptime_ms = 0,
                                  .cpus = 1,
                                  .uncertainty_ns = 0,
                                  .origin = xc::forever - 7,
                                  .scale = 1ull << 31};
    static_assert(xc::monotonic::from_counter(wrap, 12) == 10);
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
            require(queue.first_time() == xc::forever && !queue.expired(xc::forever),
                    "empty timer queue");
            return;
        }
        const auto [time, index] = *model.begin();
        if (time)
            require(!queue.expired(time - 1), "early expiration");
        require(queue.first_time() == time && queue.expired(time) == ids[index],
                "wrong earliest live timer");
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
                    state[i].publish({1, xc::u8(i), i % 3 == 1 && i % 2, true,
                                      i % 3 == 1 ? Phase::word : Phase::sleep});
                }
            }
            step.arrive_and_wait();
        }
    });
    for (unsigned round = 0; round < rounds; ++round) {
        for (unsigned i = 0; i < count; ++i) {
            old.arm(nodes[i], original(i), round);
            state[i].publish({.armed = true, .reason = Phase::event});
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
                    require(wait.reason == Phase::word && wait.lane == xc::u8(i) &&
                                wait.shared == bool(i % 2) &&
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

void wake_targets() {
    using kernel::sched::WakeTargets;
    constexpr unsigned count = 513;
    WakeTargets targets[count]{};
    WakeTargets::initialize(count, [&](unsigned i) -> WakeTargets & { return targets[i]; });
    kernel::WaitState state;
    for (const auto cpu : {8u, 31u, 63u, 64u, 65u, 254u, 255u, 512u, 65535u}) {
        state.publish({xc::CpuId(cpu), xc::u8(cpu), true, true, kernel::Phase::word});
        const auto wait = state.read();
        require(wait.armed_on(cpu) && wait.shared, "overlapping timer owner");
        state = kernel::Phase::scheduled;
        require(!state.read().armed_on(cpu), "live timer after wake");
    }

    for (unsigned round = 0; round < 3; ++round) {
        for (auto cpu : {0u, 63u, 64u, 255u, 512u, 0u, 512u})
            targets[1].add(cpu);
        targets[512].add(129);
        xc::u64 words[(count + 63) / 64]{};
        unsigned sent = 0;
        const auto deliver = [&](xc::u64 members, unsigned base) {
            require(members && base < count && !(base % 64) && !words[base / 64],
                    "duplicate or invalid wake word");
            words[base / 64] = members;
            ++sent;
        };
        targets[1].flush(deliver);
        targets[1].flush(deliver);
        require(sent == 4 && words[0] == ((1ull << 63) | 1) && words[1] == 1 &&
                    words[3] == (1ull << 63) && words[8] == 1,
                "wake coalescing across groups");
        targets[512].flush(deliver);
        require(sent == 5 && words[2] == 2, "wake row alias");
    }
}

void parking() {
    constexpr unsigned owners = 2, senders = 4, first = 62, rounds = 1536;
    constexpr unsigned control = owners + senders;
    static_assert(first + senders <= slots && cpus > control + 1);
    constexpr unsigned unrelated = cpus - 1;
    Parking placement[cpus];
    require(placement[unrelated].park([] { return true; }), "unrelated park");
    for (unsigned cpu = 0; cpu < owners; ++cpu) {
        require(placement[cpu].park([] { return true; }), "initial park");
        placement[cpu].activate();
    }
    require(placement[unrelated].parked(), "control path changed a parked peer");

    Node nodes[senders];
    Inbox<Node> posted[owners];
    Pressure pressure[owners];
    bool wakes[senders]{};
    Payload messages[senders];
    std::barrier phase(control + 1);
    std::array<std::jthread, control + 1> workers;
    for (unsigned cpu = 0; cpu < workers.size(); ++cpu) {
        workers[cpu] = std::jthread([&, cpu] {
            LocalQueue<Node> ready;
            for (unsigned round = 0; round < rounds; ++round) {
                // The ordinary scheduling path can now overlap a peer's
                // final rescan even while holding a process gate.
                if (cpu == control) {
                    phase.arrive_and_wait();
                    for (unsigned i = 0; i < owners; ++i)
                        require(pressure[i].hint(posted[i]) <= senders, "unbounded placement hint");
                    require(placement[cpu].park([] { return true; }), "control park");
                    require(placement[cpu].parked() && placement[unrelated].parked(),
                            "lost unrelated park");
                    placement[cpu].activate();
                    phase.arrive_and_wait();
                    require(!placement[cpu].parked(), "restored a cleared idle bit");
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
                    require(posted[dest].post(nodes[sender]), "duplicate handoff");
                    wakes[sender] = placement[dest].claim();
                    phase.arrive_and_wait();
                    phase.arrive_and_wait();
                    continue;
                }

                const auto admit = [&] {
                    require(pressure[cpu].arrive(posted[cpu].drain(ready)), "admission overflow");
                };
                const auto park = [&] {
                    (void)placement[cpu].park([&] {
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
                    notifications += wakes[i] && target(i) == cpu;
                }
                // A wake and a successful rescan can both win. A CPU
                // that would halt with an empty FIFO must have a wake.
                require(notifications <= 1 && (ready.count() || notifications),
                        "lost or extra IPI");
                require(order != 0 || notifications == 1, "parked owner missed wake");
                require(order != 1 || !notifications, "wake before park");
                require(!placement[cpu].parked() && placement[unrelated].parked(),
                        "stale idle bit");
                require(pressure[cpu].hint(posted[cpu]) == senders / owners, "wrong total");
                admit();
                require(ready.count() == senders / owners && !posted[cpu].pending(),
                        "missing handoff");
                while (ready.count()) {
                    auto *node = ready.take();
                    require(node, "undispatched handoff");
                    const auto sender = unsigned(node - nodes);
                    require(sender < senders && target(sender) == cpu, "wrong owner");
                    require(messages[sender] == payload(round, sender + owners, first + sender),
                            "incomplete handoff");
                    require(pressure[cpu].depart(), "departure underflow");
                }
                require(!pressure[cpu].hint(posted[cpu]), "stale assignment");
                phase.arrive_and_wait();
            }
        });
    }
}

// Check both topology and queue ownership after promotion, arbitrary
// cancellation and reuse. A recycled waiter can immediately use its links.
void key_queues() {
    struct Node {
        Links<Node> links;
        KeyTree<Node>::Hook key_hook;
    };

    constexpr unsigned count = 4097;
    WordQueues<Node> queues;
    std::vector<std::array<Node, 3>> groups(count);
    std::set<unsigned> active;
    auto inspect = [&](auto &&self, Node *item, Node *parent, xc::u64 low,
                       xc::u64 high) -> unsigned {
        if (!item)
            return 0;
        auto &hook = item->key_hook;
        require(hook.parent == parent && low <= hook.key && hook.key < high, "wrong tree link");
        const auto a = self(self, hook.child[0], item, low, hook.key);
        const auto b = self(self, hook.child[1], item, hook.key + 1, high);
        require(hook.active && a == b && (!hook.red || (parent && !parent->key_hook.red)),
                "unbalanced red black tree");
        return a + !hook.red;
    };
    auto validate = [&] {
        auto *top = queues.lower(0);
        require(queues.pending() == !active.empty() && bool(top) == queues.pending(), "wrong root");
        while (top && top->key_hook.parent)
            top = top->key_hook.parent;
        inspect(inspect, top, nullptr, 0, ~xc::u64{});
    };
    for (unsigned i = 0; i < count; ++i) {
        for (auto &node : groups[i])
            require(queues.push(4ull * i, node), "register key");
        active.insert(i);
    }
    validate();
    std::mt19937 random(0x58434f52);
    std::vector<unsigned> order(active.begin(), active.end());
    std::ranges::shuffle(order, random);
    for (auto i : order) {
        auto &g = groups[i];
        const auto key = 4ull * i;
        require(queues.find(key) == &g[0] && g[0].links.previous == &g[2], "wrong FIFO");
        queues.erase(g[1]);
        require(queues.push(key, g[1]), "requeue");
        unsigned n{};
        queues.consume(g[0], g[2], [&](Node &item) {
            require(!item.links.previous && !item.links.next && !item.key_hook.linked() &&
                        &item == &g[2 * n++],
                    "bad prefix");
            item.links.next = &item;
        });
        require(n == 2 && queues.find(key) == &g[1] && g[1].links.next == &g[1],
                "head replacement");
        queues.erase(g[1]);
        active.erase(i);
        auto next = active.lower_bound(i);
        auto *head = queues.lower(key);
        require(!queues.find(key) && (next == active.end() ? !head : head == &groups[*next][0]),
                "range removal");
        if (!(active.size() % 32))
            validate();
    }
}

void cancellation_index() {
    using namespace kernel;
    WordDirectory index;
    Thread item{};
    fail_word_frame = true;
    require(!index.install(0) && !index.pending(), "partial directory");
    fail_word_frame = false;
    {
        std::barrier start(5);
        std::jthread participants[4];
        for (auto &worker : participants)
            worker = std::jthread([&] {
                start.arrive_and_wait();
                auto *lane = index.install(0);
                require(lane && index.lookup(0) == lane, "directory race");
            });
        start.arrive_and_wait();
    }
    require(word_frames == 1, "lost a publication race");
    require(index.lookup(0)->queues.push(0, item) && index.pending(), "unpublished wait");
    index.each([&](WordDomain &lane) { lane.queues.erase(item); });
    require(!index.pending(), "stale cancellation link");
}

void interrupted_owner() {
    using namespace kernel;
    constexpr u64 id = 0x7fffffff80000000ull;
    constexpr auto mine = abi::exit_owner(id);
    static_assert(u32(mine | abi::owner_waiters) != 0);
    u64 word = mine | abi::owner_waiters;
    sched::release_owner(word, id - (u64{1} << 32));
    require(word == (mine | abi::owner_waiters), "stale generation cleared a live owner");
    sched::release_owner(word, id);
    require(!word, "contended owner survived exit");

    std::barrier step(2);
    constexpr int rounds = 2048;
    std::jthread mark([&] {
        for (int i = 0; i < rounds; ++i) {
            auto expected = mine;
            step.arrive_and_wait();
            (void)__atomic_compare_exchange_n(&word, &expected, mine | abi::owner_waiters, false,
                                              __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
            step.arrive_and_wait();
        }
    });
    for (int i = 0; i < rounds; ++i) {
        word = mine;
        step.arrive_and_wait();
        sched::release_owner(word, id);
        step.arrive_and_wait();
        require(!word, "late marker revived a dead owner");
    }
}

void word_waiters() {
    using namespace kernel;
    using namespace kernel::sched;
    [[clang::no_destroy]] static FixtureProcess peers[3]{};
    [[clang::no_destroy]] static vm::Region region{};
    static Thread nodes[6]{};
    WordDomain domain;
    const Word shared{0x1000, 0x2000, &region, 0x8000};
    WordWake wake(domain, shared);
    const auto link = [&](unsigned index, unsigned owner, u64 va, u64 offset) {
        auto &t = nodes[index];
        t.process = &peers[owner];
        t.word_va = va;
        t.word_region = &region;
        t.word_order = ++domain.issued;
        require(domain.queues.push(offset, t), "missing shared registration");
    };
    link(0, 0, 0x3000, shared.offset);
    link(2, 1, 0x4000, shared.offset);
    link(3, 2, 0x5000, 0x9000);
    link(4, 2, 0x6000, shared.offset);

    unsigned probed = 0, woke = 0;
    const auto deliver = [&](Thread &t) {
        require(!t.links.next && !t.links.previous, "published a linked waiter");
        woke |= 1u << (&t - nodes);
        t.links.next = nodes + 3; // Immediate reuse.
    };
    auto result = wake.attempt(
        3,
        [&](Owner target) {
            require(target == Owner{peers[probed++]}, "shared wake missed an owner");
            return probed < 3;
        },
        deliver);
    require(result == std::unexpected(Status::busy) && !woke &&
                domain.queues.find(shared.offset) == nodes && nodes[0].links.previous == nodes + 4,
            "partial shared wake");
    result = wake.attempt(
        2,
        [&](Owner target) {
            require(target != Owner{peers[2]}, "overextended shared wake");
            return true;
        },
        deliver);
    require(result && *result == 2 && woke == 5 && domain.queues.find(shared.offset) == nodes + 4,
            "wrong shared prefix");
    result = wake.attempt(1, [&](Owner target) { return target == Owner{peers[2]}; }, deliver);
    require(result && *result == 1 && woke == 21 && domain.queues.find(0x9000) == nodes + 3,
            "skipped alias or corrupted offset");
    domain.queues.erase(nodes[3]);

    WordDomain local;
    require(local.queues.push(shared.va, nodes[5]), "missing private registration");
    result = WordWake(local, Word{shared.va}).attempt(3, [](Owner) { return false; }, deliver);
    require(result && *result == 1 && woke == 53 && !local.queues.pending(), "wrong private wake");

    // Change the head while the caller re-acquires its peer. The old
    // thread is immediately reused on a different key in the same region.
    woke = 0;
    link(0, 0, 0x3000, shared.offset);
    link(1, 1, 0x4000, shared.offset);
    link(2, 2, 0x5000, shared.offset);
    link(3, 2, 0x6000, shared.offset);
    link(4, 0, 0x7000, shared.offset);
    link(5, 1, 0x8000, shared.offset);
    Owner held;
    const auto covered = [&](Owner peer) { return peer == Owner{peers[0]} || peer == held; };
    unsigned handoffs = 0;
    result = wake.ordered(
        4, covered,
        [&](Owner peer) {
            Guard other;
            require(other.try_acquire(domain.lock), "waiting for owner under word lock");
            require(++handoffs <= 2 && peer == Owner{peers[handoffs]}, "stale word handoff");
            if (handoffs == 1) {
                domain.queues.erase(nodes[1]);
                link(1, 1, 0x9000, 0xa000);
            }
            held = peer;
            return true;
        },
        deliver);
    require(result && *result == 4 && woke == 29 && handoffs == 2 &&
                nodes[5].links.next == nodes + 5,
            "wrong ordered wake prefix");
    domain.queues.erase(nodes[1]);
    domain.queues.erase(nodes[5]);

    // A stream of replacements must not extend the first observation.
    held = {};
    woke = handoffs = 0;
    link(0, 1, 0x3000, shared.offset);
    result = wake.ordered(
        ~usize{}, covered,
        [&](Owner peer) {
            Guard other(domain.lock);
            require(++handoffs == 1, "unbounded owner retries");
            domain.queues.erase(nodes[0]);
            link(0, 2, 0x3000, shared.offset);
            held = peer;
            return true;
        },
        deliver);
    require(result && !*result && !woke && handoffs == 1, "woke an uncovered replacement");
    result = wake.ordered(1, covered, [](Owner) { return false; }, deliver);
    require(result == std::unexpected(Status::cancelled) && !woke, "stopped caller woke a peer");
    result = wake.ordered(
        ~usize{}, covered,
        [&](Owner peer) {
            Guard other(domain.lock);
            link(1, 2, 0x4000, shared.offset);
            held = peer;
            return true;
        },
        deliver);
    require(result && *result == 1 && woke == 1, "new arrivals enlarged the wake limit");
    domain.queues.erase(nodes[1]);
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
    cpu.enqueue(threads[1]);
    require(!cpu.changes.pending(), "unexpected initial control");
    require(cpu.changes.post(threads[1]), "control post");
    cpu.enqueue(threads[2]);
    require(!cpu.dispatch_after_wait() && !cpu.current && cpu.ready.count() == 2 &&
                cpu.switches.read() == 0 && Cpu::load_hint(0) == 2,
            "replacement passed pending control");
    auto *stopped = cpu.changes.take();
    require(stopped == &threads[1] && cpu.ready.erase(*stopped), "missing stopped assignment");
    cpu.depart();
    require(cpu.dispatch_after_wait() == &threads[2] && cpu.switches.read() == 1 &&
                !cpu.ready.count() && Cpu::load_hint(0) == 1,
            "lost replacement after stop");
    cpu.current = nullptr;
    cpu.depart();
    require(!Cpu::load_hint(0), "stale replacement credit");
}

void sample_balances() {
    struct Row {
        kernel::LocalBalance live;
    } rows[2];

    auto sample = [&] { return kernel::LocalBalance::sample(rows, &Row::live); };
    std::atomic<bool> done{};
    constexpr unsigned rounds = 50000;
    std::thread publisher([&] {
        for (unsigned i = 0; i < rounds; ++i) {
            rows[0].live.credit();
            rows[1].live.debit();
        }
        done.store(true);
    });
    do {
        require(sample() <= rounds, "remote debit underflowed a live sample");
    } while (!done.load());
    publisher.join();
    require(!sample(), "remote completion lost a credit");
}

void cpu_samples() {
    using namespace kernel;
    using sched::Cpu;
    const auto before = Cpu::sample_one(0);
    Cpu::local().switches.add(1ull << 35);
    Cpu::local().ticks.add(1ull << 44);
    const auto after = Cpu::sample_one(0);
    require(before && after && after->switches - before->switches == 1ull << 35 &&
                after->timer_irqs - before->timer_irqs == 1ull << 44,
            "truncated CPU sample");
    require(Cpu::sample_one(arch::cpu_count()) == std::unexpected(Status::invalid) &&
                Cpu::sample_one(1ull << 32) == std::unexpected(Status::invalid),
            "sampled an offline CPU or truncated its index");
}

void bounded_admission() {
    using namespace kernel;
    ProcessGate gates[3];
    const Owner caller{gates[0]}, target{gates[1]}, closed{gates[2]};
    TaskGuard delayed(closed);
    unsigned calls{};
    auto outcome = sched::participate(sched::Cpu::local(), caller, [&](auto &row) -> Result<> {
        const auto &owners = row.owners();
        require(owners.contains(caller) && !owners.contains(closed) && !owners.contains(target) &&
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
    TaskGuard drained;
    drained.acquire(caller, target);
}

void ordered_domain() {
    using namespace kernel;
    WordDomain domain;
    auto &lock = domain.lock;
    Guard first;
    require(first.try_acquire(lock), "initial word claim");
    std::latch queued(1), behind(1), resume(1);
    unsigned sequence{};
    auto wait = [&](std::latch &ready, unsigned turn) {
        bool announced = false;
        Guard ordered;
        ordered.acquire(lock, [&] {
            if (!announced) {
                announced = true;
                ready.count_down();
                resume.wait();
            }
        });
        require(sequence == turn, "word owner lost its turn");
        ++sequence;
    };
    std::jthread waiter([&] { wait(queued, 1); });
    queued.wait();
    std::jthread follower([&] { wait(behind, 2); });
    behind.wait();
    sequence = 1;
    first.reset();
    Guard late;
    require(!late.try_acquire(lock), "late claim passed ordered word waiter");
    resume.count_down();
    waiter.join();
    follower.join();
    require(late.try_acquire(lock) && sequence == 3, "word claim remained closed");
}

void publication() {
    constexpr unsigned producers = 8, rounds = 256;
    Node nodes[queue_items];
    Inbox<Node> posted;
    Controls changes;
    LocalQueue<Node> ready;
    Payload messages[queue_items];
    std::barrier boundary(producers + 1);
    std::atomic<unsigned> finished{};
    unsigned fresh[producers]{};
    {
        std::array<std::jthread, producers> senders;
        for (unsigned id = 0; id < producers; ++id) {
            senders[id] = std::jthread([&, id] {
                for (unsigned round = 0; round < rounds; ++round) {
                    boundary.arrive_and_wait();
                    // Rotate the sender of every node on each reuse.
                    for (unsigned slot = (id + round) % producers; slot < queue_items;
                         slot += producers) {
                        messages[slot] = payload(round, id, slot);
                        require(posted.post(nodes[slot]), "node reused before consumption");
                    }
                    fresh[id] += changes.post(nodes[63]);
                    fresh[id] += changes.post(nodes[64]);
                    finished.fetch_add(1, std::memory_order_relaxed);
                    boundary.arrive_and_wait();
                }
            });
        }

        for (unsigned round = 0; round < rounds; ++round) {
            LocalQueue<Node> accepted;
            unsigned last[producers]{};
            const auto admit = [&] {
                posted.drain(accepted);
                while (auto *node = accepted.take()) {
                    const auto slot = unsigned(node - nodes);
                    require(slot < queue_items && ready.push(*node), "duplicate remote assignment");
                    const auto id = (slot + producers - round % producers) % producers;
                    require(messages[slot] == payload(round, id, slot), "partial or stale payload");
                    require(last[id] < slot + 1, "out of producer order");
                    last[id] = slot + 1;
                }
            };
            finished.store(0, std::memory_order_relaxed);
            boundary.arrive_and_wait();
            // The relaxed counter only bounds the drain loop. Publication
            // of ordinary payload bytes depends on the inbox itself.
            while (finished.load(std::memory_order_relaxed) != producers) {
                admit();
                std::this_thread::yield();
            }
            admit();
            boundary.arrive_and_wait();
            admit();
            require(!posted.pending() && ready.count() == queue_items, "lost remote assignment");
            const auto batch = changes.count();
            require(batch == 2, "uncoalesced or missing control request");
            for (unsigned i = 0; i < batch; ++i) {
                auto *node = changes.take();
                require((node == &nodes[63] || node == &nodes[64]) && ready.erase(*node),
                        "change before admission");
                if (!i)
                    require(changes.post(*node), "racing repost after removal");
            }
            require(changes.count() == 1 && changes.take(), "new request extended the batch");
            require(!changes.pending() && ready.count() == queue_items - 2,
                    "missed coalesced change");
            for (unsigned n = 0; n < queue_items - 2; ++n) {
                auto *node = ready.take();
                require(node && node != &nodes[63] && node != &nodes[64],
                        "dispatched cancelled node");
            }
            require(!ready.count() && !ready.take(), "stale assignment");
        }
    }
    unsigned total = 0;
    for (auto count : fresh)
        total += count;
    require(total == 2 * rounds, "multiple senders claimed one control");
}

// A sender can be delayed in CAS while the destination consumes and
// republishes a different node at the very same address. Recycle each
// address independently without a common barrier between generations.
void reuse() {
    constexpr unsigned producers = 4, rounds = 1024;
    Node nodes[producers];
    unsigned received[producers]{};
    std::atomic<unsigned> returned[producers]{};
    Payload messages[producers];
    Inbox<Node> posted;
    Controls changes;
    LocalQueue<Node> ready;
    std::array<std::jthread, producers> senders;
    for (unsigned id = 0; id < producers; ++id)
        senders[id] = std::jthread([&, id] {
            for (unsigned round = 0; round < rounds; ++round) {
                while (returned[id].load(std::memory_order_acquire) != round)
                    std::this_thread::yield();
                nodes[id] = {};
                messages[id] = payload(round, id, id);
                require(posted.post(nodes[id]) && changes.post(nodes[id]), "premature reuse");
            }
        });
    for (unsigned left = producers * rounds; left;) {
        auto *node = changes.take();
        if (!node) {
            std::this_thread::yield();
            continue;
        }
        posted.drain(ready);
        const auto id = unsigned(node - nodes);
        require(id < producers && ready.erase(*node) &&
                    messages[id] == payload(received[id], id, id),
                "recycled alias or stale generation");
        returned[id].store(++received[id], std::memory_order_release);
        --left;
    }
    require(!posted.pending() && !posted.count_hint() && !changes.pending() && !ready.count(),
            "lost reclaimed assignment");
}
} // namespace

int main() {
    kernel::sched::Cpu::initialize();
    tickets<kernel::TicketLock>();
    tickets<kernel::BlockingLock>();
    queues();
    loads();
    controls();
    deadlines();
    remote_timers();
    key_queues();
    cancellation_index();
    require(!kernel::word_frames, "leaked wait directory");
    interrupted_owner();
    word_waiters();
    bounded_admission();
    ordered_domain();
    replacement();
    sample_balances();
    cpu_samples();
    publication();
    reuse();
    wake_targets();
    parking();
    std::puts("CPU-local scheduler checks passed");
}
