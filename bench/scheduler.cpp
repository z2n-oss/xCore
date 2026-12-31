#include "tournament.hpp"
#include "index/deadlines.hpp"
#include "../kernel/index/ready.hpp"
#include "../kernel/diag/trace.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <random>
#include <sched.h>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kernel {
[[noreturn]] void panic(const char *reason) {
    std::cerr << reason << '\n';
    std::abort();
}
} // namespace kernel

namespace bench {
namespace {
using namespace xc;
using namespace kernel::index;
using Clock = std::chrono::steady_clock;
constexpr unsigned slots = 96, max_cpus = 8, rounds = 9;
constexpr u64 forever = ~u64{};

void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

// Compact controls deliberately avoid touching the rest of the Thread.
template <bool Bitmap> struct Search {
    u64 serial{}, order[slots]{};
    u8 masks[slots]{};
    u64 active[Bitmap ? 2 : 1]{};

    void push(unsigned i, u64 mask) {
        masks[i] = mask;
        order[i] = ++serial;
        if constexpr (Bitmap)
            active[i / 64] |= 1ull << (i % 64);
    }

    void erase(unsigned i) {
        masks[i] = 0;
        if constexpr (Bitmap)
            active[i / 64] &= ~(1ull << (i % 64));
    }

    unsigned take(unsigned cpu) {
        unsigned best = slots;
        u64 first = forever;
        const auto inspect = [&](unsigned i) {
            if ((masks[i] & (1u << cpu)) && order[i] < first) {
                first = order[i];
                best = i;
            }
        };
        if constexpr (Bitmap) {
            for (unsigned word = 0; word < 2; ++word)
                for (auto bits = active[word]; bits; bits &= bits - 1)
                    inspect(word * 64 + std::countr_zero(bits));
        } else {
            for (unsigned i = 0; i < slots; ++i)
                inspect(i);
        }
        if (best != slots)
            erase(best);
        return best;
    }
};

struct Fifo {
    struct Entry {
        u8 previous, next, mask;
    };

    Entry data[slots + 1]{};

    void erase(unsigned slot) {
        auto &item = data[slot + 1];
        if (!item.mask)
            return;
        data[item.previous].next = item.next;
        data[item.next].previous = item.previous;
        item.mask = 0;
    }

    void push(unsigned slot, u64 mask) {
        erase(slot);
        const auto id = u8(slot + 1);
        const auto last = data[0].previous;
        data[id] = {last, 0, u8(mask)};
        data[last].next = id;
        data[0].previous = id;
    }

    unsigned take(unsigned cpu) {
        for (unsigned i = data[0].next; i; i = data[i].next) {
            if (data[i].mask & (1u << cpu)) {
                erase(i - 1);
                return i - 1;
            }
        }
        return slots;
    }
};

// Indexed minimum heap. Each slot has at most one finite deadline. A wake
// or cancellation removes it immediately, even if the thread slot is about
// to be reused. Equal expiration times are ordered by thread slot.
template <unsigned N, unsigned Arity = 2> class TimerHeap {
    static_assert(N && N <= 255 && Arity >= 2 && Arity <= 16);
    static constexpr u64 forever = ~u64{};
    using Id = u8;

    struct Entry {
        u64 time;
        Id slot;

        bool before(Entry other) const {
            return time == other.time ? slot < other.slot : time < other.time;
        }
    };

    // Positions start at one. Zero denotes a thread without a timer.
    u64 times_[N + 1]{};
    Id slots_[N + 1]{};
    Id position_[N]{};
    Id size_{};

    Entry get(unsigned i) const { return {times_[i], slots_[i]}; }

    void put(unsigned i, Entry e) {
        times_[i] = e.time;
        slots_[i] = e.slot;
        position_[e.slot] = i;
    }

    void up(unsigned i, Entry item) {
        while (i > 1) {
            const unsigned parent = (i - 2) / Arity + 1;
            const auto value = get(parent);
            if (!item.before(value))
                break;
            put(i, value);
            i = parent;
        }
        put(i, item);
    }

    void down(unsigned i, Entry item) {
        for (;;) {
            const unsigned first = (i - 1) * Arity + 2;
            if (first > size_)
                break;
            unsigned child = first;
            if constexpr (Arity == 2) {
                // In the binary case the comparison result is exactly
                // the offset of the winning child.
                if (first < size_)
                    child += get(first + 1).before(get(first));
            } else {
                for (unsigned j = first + 1; j < first + Arity && j <= size_; ++j)
                    if (get(j).before(get(child)))
                        child = j;
            }
            const auto value = get(child);
            if (!value.before(item))
                break;
            put(i, value);
            i = child;
        }
        put(i, item);
    }

    void replace(unsigned i, Entry item) {
        if (item.before(get(i)))
            up(i, item);
        else
            down(i, item);
    }

  public:
    unsigned count() const { return size_; }

    bool contains(unsigned slot) const { return position_[slot]; }

    u64 earliest() const { return size_ ? times_[1] : forever; }

    // The caller unblocks the returned thread through the normal path,
    // which erases its timer and any other wait-queue registration.
    [[nodiscard]] unsigned expired(u64 now) const {
        return size_ && times_[1] <= now ? slots_[1] : N;
    }

    void erase(unsigned slot) {
        const auto i = position_[slot];
        if (!i)
            return;
        position_[slot] = 0;
        const auto last = size_--;
        if (i != last)
            replace(i, get(last));
    }

    void set(unsigned slot, u64 time) {
        if (time == forever) {
            erase(slot);
            return;
        }
        const Entry item{time, Id(slot)};
        if (const auto i = position_[slot])
            replace(i, item);
        else
            up(++size_, item);
    }
};

struct ScanTimers {
    u64 times[slots];

    ScanTimers() { std::ranges::fill(times, forever); }

    void set(unsigned i, u64 time) { times[i] = time; }

    void erase(unsigned i) { times[i] = forever; }

    unsigned expired(u64 now) const {
        u64 first = forever;
        unsigned id = slots;
        for (unsigned i = 0; i < slots; ++i)
            if (times[i] < first) {
                first = times[i];
                id = i;
            }
        return first <= now ? id : slots;
    }
};

// The synthetic timer driver advances one tick at a time and only rearms
// into the future. This permits a single sweep per tick, including bursts,
// as in the original scheduler. It cannot answer arbitrary minimum queries.
struct SweepTimers : ScanTimers {
    u64 tick{};
    unsigned cursor{};

    unsigned expired(u64 now) {
        if (now != tick) {
            tick = now;
            cursor = 0;
        }
        while (cursor < slots && times[cursor] > now)
            ++cursor;
        return cursor;
    }
};

// Search from the tail to favor recurring timers inserted with later dates.
struct OrderedTimers {
    struct Entry {
        u64 time;
        u8 previous, next;
    };

    Entry data[slots + 1]{};

    void erase(unsigned slot) {
        auto &item = data[slot + 1];
        if (data[item.previous].next != slot + 1)
            return;
        data[item.previous].next = item.next;
        data[item.next].previous = item.previous;
        item = {};
    }

    void set(unsigned slot, u64 time) {
        erase(slot);
        if (time == forever)
            return;
        const auto id = u8(slot + 1);
        auto previous = data[0].previous;
        while (previous &&
               (data[previous].time > time || (data[previous].time == time && previous > id)))
            previous = data[previous].previous;
        const auto next = data[previous].next;
        data[id] = {time, previous, next};
        data[previous].next = id;
        data[next].previous = id;
    }

    unsigned expired(u64 now) const {
        const auto id = data[0].next;
        return id && data[id].time <= now ? id - 1u : slots;
    }
};

enum class Action : u8 { put, erase, query };

struct Step {
    Action action;
    unsigned slot;
    u64 value{};
};

struct Work {
    std::string name;
    unsigned cpus{};
    std::vector<Step> steps;
    unsigned queries{}, peak{};
};

// The kernel trace records scheduling opportunities and counts, not the
// original IDs or masks. Reconstruct the exact counts at every decision
// under two alternative assumptions about the missing affinity masks.
class Schedule {
    std::mt19937 &random_;
    Work work_;
    std::vector<unsigned> order_;
    u64 masks_[slots]{};

  public:
    Schedule(std::string name, unsigned cpus, std::mt19937 &random)
        : random_(random), work_{std::move(name), cpus, {}} {}

    void erase(unsigned slot) {
        work_.steps.push_back({Action::erase, slot});
        if (masks_[slot])
            std::erase(order_, slot);
        masks_[slot] = 0;
    }

    void push(unsigned slot, u64 mask) {
        work_.steps.push_back({Action::put, slot, mask});
        if (masks_[slot])
            std::erase(order_, slot);
        masks_[slot] = mask;
        order_.push_back(slot);
        work_.peak = std::max(work_.peak, unsigned(order_.size()));
    }

    unsigned dispatch(unsigned cpu) {
        const auto it =
            std::ranges::find_if(order_, [&](unsigned i) { return masks_[i] & (1ull << cpu); });
        const unsigned selected = it == order_.end() ? slots : *it;
        work_.steps.push_back({Action::query, selected, cpu});
        ++work_.queries;
        if (selected != slots) {
            masks_[selected] = 0;
            order_.erase(it);
        }
        return selected;
    }

    void match(unsigned cpu, unsigned total, unsigned eligible, bool pinned) {
        const auto cpus = work_.cpus;
        require(cpu < cpus && total <= slots && eligible <= total &&
                    (cpus > 1 || eligible == total),
                "invalid runnable counts");
        std::array<std::vector<unsigned>, 2> groups;
        for (auto i : order_)
            groups[(masks_[i] >> cpu) & 1].push_back(i);
        const unsigned targets[] = {total - eligible, eligible};
        for (unsigned group : {0u, 1u}) {
            auto &members = groups[group];
            while (members.size() > targets[group]) {
                const auto offset = random_() % members.size();
                erase(members[offset]);
                members.erase(members.begin() + offset);
            }
        }
        for (unsigned group : {0u, 1u}) {
            for (unsigned n = groups[group].size(); n < targets[group]; ++n) {
                unsigned slot;
                do {
                    slot = random_() % slots;
                } while (masks_[slot]);
                const auto core = group ? cpu : (cpu + 1 + random_() % (cpus - 1)) % cpus;
                push(slot, group && !pinned ? (1u << cpus) - 1 : 1u << core);
            }
        }
        require((dispatch(cpu) != slots) == bool(eligible), "invalid synthesized dispatch");
    }

    void drain() {
        while (!order_.empty())
            erase(order_.back());
    }

    Work finish() {
        drain();
        return std::move(work_);
    }
};

std::vector<Work> recorded(const char *path, u32 seed) {
    using namespace kernel::trace;
    std::ifstream input(path, std::ios::binary);
    Header h{};
    input.read(reinterpret_cast<char *>(&h), sizeof(h));
    require(input && std::string_view(h.signature, 7) == "XCTRACE" && h.size == sizeof(Record) &&
                h.count <= 65536,
            "invalid trace");
    std::vector<Record> records;
    for (unsigned i = 0; i < h.count; ++i) {
        Record record{};
        input.read(reinterpret_cast<char *>(&record), sizeof(record));
        require(bool(input), "truncated trace");
        if (record.op == Op::schedule)
            records.push_back(record);
    }
    require(!records.empty(), "missing scheduler observations");
    const auto cpus = records.front().d;
    require(cpus && cpus <= max_cpus, "unsupported CPU count");
    std::vector<Work> result;
    for (bool pinned : {false, true}) {
        std::mt19937 random(seed);
        Schedule schedule("sample-" + std::to_string(cpus) + (pinned ? "-pinned" : "-wide"), cpus,
                          random);
        for (auto &r : records) {
            require(r.d == cpus && r.a < cpus && r.b <= slots && r.c <= r.b, "trace limits");
            schedule.match(r.a, r.b, r.c, pinned);
        }
        result.push_back(schedule.finish());
    }
    return result;
}

Work stress(unsigned size, std::string policy, u32 seed) {
    std::mt19937 random(seed);
    Schedule schedule(policy + "-" + std::to_string(size), max_cpus, random);
    const auto mask = [&](unsigned slot) -> u64 {
        if (policy == "wide")
            return (1u << max_cpus) - 1;
        if (policy == "pinned")
            return 1u << (slot % max_cpus);
        if (policy == "ineligible")
            return 1u << (slot % (max_cpus - 1));
        return 1u + random() % ((1u << max_cpus) - 1);
    };
    for (unsigned i = 0; i < size; ++i)
        schedule.push(i, mask(i));
    for (unsigned i = 0; i < 4096; ++i) {
        const auto id =
            schedule.dispatch(policy == "ineligible" ? max_cpus - 1 : random() % max_cpus);
        if (id != slots)
            schedule.push(id, mask(id));
        if (i % 16 == 0) {
            const auto victim = random() % size;
            schedule.erase(victim);
            schedule.push(victim, mask(victim));
        }
    }
    return schedule.finish();
}

Work promotion(u32 seed) {
    std::mt19937 random(seed);
    Schedule schedule("promote-drain", max_cpus, random);
    for (unsigned i = 0; i < 512; ++i) {
        for (unsigned slot = 0; slot < 9; ++slot)
            schedule.push(slot, slot % 2 ? 1u << (slot % max_cpus) : (1u << max_cpus) - 1);
        for (unsigned cpu = 0; cpu < max_cpus; ++cpu)
            schedule.dispatch(cpu);
        schedule.drain();
    }
    return schedule.finish();
}

enum class TimerPattern { normal, burst, churn };

Work timers(unsigned size, TimerPattern pattern, u32 seed) {
    const bool clustered = pattern == TimerPattern::burst;
    const bool churn = pattern == TimerPattern::churn;
    const std::string prefix = clustered ? "burst-" : churn ? "churn-" : "timers-";
    Work work{prefix + std::to_string(size), 0, {}};
    std::mt19937 random(seed);
    std::array<unsigned, slots> spread;
    std::iota(spread.begin(), spread.end(), 0);
    std::shuffle(spread.begin(), spread.end(), random);
    std::array<u64, slots> times;
    times.fill(forever);
    std::set<std::pair<u64, unsigned>> model;
    auto change = [&](unsigned i, u64 time, bool cancel = false) {
        model.erase({times[i], i});
        times[i] = time;
        if (time != forever)
            model.emplace(time, i);
        work.peak = std::max(work.peak, unsigned(model.size()));
        work.steps.push_back({cancel ? Action::erase : Action::put, i, time});
    };
    auto delay = [&]() -> u64 { return clustered ? 32 : 1 + random() % 128; };
    for (unsigned i = 0; i < size; ++i)
        change(spread[i], delay());
    for (u64 now = 1; now <= 4096; ++now) {
        // Include heavy cancel/rearm traffic independent of expiration.
        const auto changes = churn ? 16u : unsigned(!clustered && now % 4 == 0);
        for (unsigned n = 0; n < changes; ++n) {
            const auto id = spread[random() % size];
            if (random() % 2)
                change(id, forever, true);
            change(id, now + delay());
        }
        for (;;) {
            ++work.queries;
            const auto [time, id] = *model.begin();
            if (time > now) {
                work.steps.push_back({Action::query, slots, now});
                break;
            }
            work.steps.push_back({Action::query, id, now});
            change(id, forever, true);
            change(id, now + delay());
        }
    }
    for (unsigned i = 0; i < size; ++i)
        change(spread[i], forever, true);
    return work;
}

template <class T> void configure(T &index, unsigned cpus) {
    if constexpr (requires { index.configure(cpus); })
        index.configure(cpus);
}

template <class T, bool Verify> u64 replay(T &index, const Work &work) {
    constexpr bool scheduler = requires { index.take(0); };
    u64 checksum = 0;
    for (const auto &step : work.steps) {
        switch (step.action) {
        case Action::put:
            if constexpr (scheduler)
                index.push(step.slot, step.value);
            else
                index.set(step.slot, step.value);
            break;
        case Action::erase:
            index.erase(step.slot);
            break;
        case Action::query: {
            unsigned actual;
            if constexpr (scheduler)
                actual = index.take(step.value);
            else
                actual = index.expired(step.value);
            if constexpr (Verify)
                require(actual == step.slot, "selection mismatch");
            checksum += actual;
            break;
        }
        }
    }
    return checksum;
}

template <class T> double sample(const Work &work, unsigned micros) {
    T index{};
    configure(index, work.cpus);
    if (!micros) {
        replay<T, true>(index, work);
        replay<T, true>(index, work);
        return 0;
    }
    u64 checksum = 0;
    usize steps = 0;
    const auto start = Clock::now();
    const auto until = start + std::chrono::microseconds(micros);
    auto end = start;
    do {
        checksum += replay<T, false>(index, work);
        steps += work.steps.size();
        end = Clock::now();
    } while (end < until);
    asm volatile("" : : "r"(checksum) : "memory");
    return std::chrono::duration<double, std::nano>(end - start).count() / steps;
}

struct Runner {
    const char *name;
    usize bytes;
    double (*run)(const Work &, unsigned);

    template <class T> static constexpr Runner make(const char *label) {
        return {label, sizeof(T), sample<T>};
    }
};

constexpr std::array schedulers{
    Runner::make<Search<false>>("scan"),
    Runner::make<Search<true>>("bitmap"),
    Runner::make<Fifo>("fifo"),
    Runner::make<ReadyLanes<slots, max_cpus, false>>("per-cpu"),
    Runner::make<ReadyLanes<slots, max_cpus>>("shared"),
    Runner::make<Ready<slots, max_cpus>>("packed"),
};

// The trace can replace a timer in place. The live queue lends the
// kernel exactly one node per waiting thread and requires an explicit
// erase before reuse. Include this conversion and the real leaf lock.
struct ActiveTimers {
    DeadlineQueue queue;
    Deadline nodes[slots];
    bool active[slots]{};

    void erase(unsigned i) {
        if (std::exchange(active[i], false))
            queue.erase(nodes[i]);
    }

    void set(unsigned i, u64 time) {
        erase(i);
        if (time != forever) {
            active[i] = true;
            queue.arm(nodes[i], i + 1, time);
        }
    }

    unsigned expired(u64 at) {
        auto id = queue.expired(at);
        return id ? unsigned(id - 1) : slots;
    }
};

constexpr std::array clocks{
    Runner::make<SweepTimers>("tick-scan"),       Runner::make<ScanTimers>("min-scan"),
    Runner::make<OrderedTimers>("ordered"),       Runner::make<TimerHeap<slots, 2>>("heap2"),
    Runner::make<TimerHeap<slots, 4>>("heap4"),   Runner::make<TimerHeap<slots, 8>>("heap8"),
    Runner::make<Deadlines<slots>>("tournament"), Runner::make<ActiveTimers>("active"),
};

template <usize Count>
void run(const Work &work, const std::array<Runner, Count> &candidates, std::mt19937 *random) {
    std::array<std::array<double, rounds>, Count> results{};
    std::array<unsigned, Count> order{};
    std::iota(order.begin(), order.end(), 0);
    for (auto &c : candidates) {
        try {
            c.run(work, 0);
        } catch (const std::exception &e) {
            throw std::runtime_error(work.name + "/" + c.name + " " + e.what());
        }
        if (random)
            c.run(work, 500);
    }
    if (!random)
        return;
    for (unsigned round = 0; round < rounds; ++round) {
        std::shuffle(order.begin(), order.end(), *random);
        for (auto i : order)
            results[i][round] = candidates[i].run(work, 3000);
    }
    for (unsigned i = 0; i < Count; ++i) {
        auto sorted = results[i];
        std::ranges::sort(sorted);
        std::cout << work.name << ',' << candidates[i].name << ',' << work.peak << ','
                  << work.queries << ',' << work.steps.size() << ',' << candidates[i].bytes << ','
                  << std::fixed << std::setprecision(3) << sorted[rounds / 2];
        for (auto value : results[i])
            std::cout << ',' << value;
        std::cout << '\n';
    }
    std::cout.flush();
}

template <unsigned Capacity, class T = Ready<Capacity, max_cpus>> void check_ready(unsigned cpus) {
    T queue{};
    queue.configure(cpus);
    // Include the last representable slot, which uses byte ID 255.
    for (unsigned i = 0; i < Capacity; ++i)
        queue.push(i, 1u << (i % cpus));
    for (unsigned i = 0; i < Capacity; ++i)
        require(queue.take(i % cpus) == i, "full runqueue");
    require(!queue.count(), "incomplete drain");
    std::mt19937 random(0x335a + cpus);
    std::vector<unsigned> order;
    u64 masks[Capacity]{};
    for (unsigned i = 0; i < 6000; ++i) {
        const auto slot = random() % Capacity;
        const auto cpu = random() % cpus;
        switch (random() % 5) {
        case 0: {
            auto next = std::ranges::find_if(order, [&](auto v) { return masks[v] & (1u << cpu); });
            const auto expected = next == order.end() ? Capacity : *next;
            require(queue.take(cpu) == expected, "oldest eligible");
            if (next != order.end()) {
                masks[expected] = 0;
                order.erase(next);
            }
            break;
        }
        case 1:
            queue.erase(slot);
            masks[slot] = 0;
            std::erase(order, slot);
            break;
        default:
            masks[slot] = i % 3 ? 1 + random() % ((1u << cpus) - 1) : (1u << cpus) - 1;
            queue.push(slot, masks[slot]);
            std::erase(order, slot);
            order.push_back(slot);
        }
        require(queue.count() == order.size(), "runnable count");
        for (unsigned j = 0; j < Capacity; ++j)
            require(queue.contains(j) == bool(masks[j]), "runqueue membership");
        for (unsigned j = 0; j < cpus; ++j) {
            const unsigned expected =
                std::ranges::count_if(order, [&](auto v) { return masks[v] & (1u << j); });
            require(queue.eligible(j) == expected, "eligible count");
        }
    }
}

template <unsigned Capacity, class T = Deadlines<Capacity>> void check_deadlines() {
    T queue{};
    for (unsigned i = Capacity; i; --i)
        queue.set(i - 1, 0);
    for (unsigned i = 0; i < Capacity; ++i) {
        require(queue.expired(0) == i, "equal deadlines");
        queue.erase(i);
    }
    std::array<u64, Capacity> model;
    model.fill(forever);
    std::mt19937 random(0x7361 + Capacity);
    for (unsigned i = 0; i < 16000; ++i) {
        const auto slot = random() % Capacity;
        switch (random() % 5) {
        case 0:
            model[slot] = forever;
            queue.erase(slot);
            break;
        case 1:
            model[slot] = forever;
            queue.set(slot, forever);
            break;
        default:
            model[slot] = i % 7 ? random() % 100 : forever - 1;
            queue.set(slot, model[slot]);
        }
        const auto first = std::ranges::min_element(model);
        const auto expected = *first == forever ? Capacity : unsigned(first - model.begin());
        require(queue.earliest() == *first && queue.expired(forever) == expected, "earliest timer");
        if (*first)
            require(queue.expired(*first - 1) == Capacity, "early wake");
        require(queue.expired(*first) == expected, "missed timeout");
        unsigned count = 0;
        for (unsigned j = 0; j < Capacity; ++j) {
            require(queue.contains(j) == (model[j] != forever), "timer membership");
            count += model[j] != forever;
        }
        require(queue.count() == count, "timer count");
    }
}

void validate() {
    check_ready<1>(1);
    check_ready<255>(8);
    for (unsigned cpus : {2, 3, 4, 8}) {
        check_ready<8>(cpus);
        check_ready<9>(cpus);
        check_ready<slots>(cpus);
        check_ready<slots, ReadyLanes<slots, max_cpus>>(cpus);
        check_ready<slots, ReadyLanes<slots, max_cpus, false>>(cpus);
    }
    check_deadlines<1>();
    check_deadlines<3>();
    check_deadlines<255>();
    check_deadlines<slots>();
    check_deadlines<slots, TimerHeap<slots, 2>>();
    check_deadlines<slots, TimerHeap<slots, 4>>();
    check_deadlines<slots, TimerHeap<slots, 8>>();
}

void pin() {
    cpu_set_t set;
    CPU_ZERO(&set);
    require(!sched_getaffinity(0, sizeof(set), &set), "cannot read CPU affinity");
    const auto *pinned = std::getenv("XCORE_BENCH_CPU");
    const auto cpu = pinned ? std::stoi(pinned) : sched_getcpu();
    require(cpu >= 0 && cpu < CPU_SETSIZE && CPU_ISSET(cpu, &set), "cannot select benchmark CPU");
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    require(!sched_setaffinity(0, sizeof(set), &set), "cannot pin benchmark");
    std::cerr << "pinned host CPU " << cpu << '\n';
}
} // namespace
} // namespace bench

int main(int argc, char **argv) try {
    using namespace bench;
    require(argc == 1 || argc >= 3, "expected trace [trace ...] seed");
    validate();
    const auto seed = argc == 1 ? 0x42 : std::stoul(argv[argc - 1]);
    std::mt19937 random(seed);
    auto *shuffle = argc == 1 ? nullptr : &random;
    const bool timers_only = argc == 3 && std::string_view(argv[1]) == "--timers";
    if (shuffle) {
        pin();
        std::cout << "workload,candidate,peak,queries,operations,bytes,median_ns";
        for (unsigned i = 1; i <= rounds; ++i)
            std::cout << ",sample_" << i;
        std::cout << '\n';
        for (int arg = 1; !timers_only && arg < argc - 1; ++arg)
            for (const auto &work : recorded(argv[arg], seed))
                run(work, schedulers, shuffle);
    }
    if (!timers_only) {
        run(promotion(seed), schedulers, shuffle);
        for (unsigned size : {1, 8, 32, 96})
            for (const auto *policy : {"wide", "pinned", "mixed", "ineligible"})
                run(stress(size, policy, seed), schedulers, shuffle);
    }
    for (unsigned size : {2, 16, 96})
        for (auto pattern : {TimerPattern::normal, TimerPattern::burst, TimerPattern::churn})
            run(timers(size, pattern, seed), clocks, shuffle);
    if (!shuffle)
        std::cout << "ready queues, deadline indexes and reference schedulers passed\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << "scheduler benchmark failed: " << e.what() << '\n';
    return 1;
}
