#include "workloads.hpp"
#include "bplus.hpp"
#include "linear.hpp"
#include "../kernel/index/packed.hpp"
#include "adaptive.hpp"
#include <barrier>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <iomanip>
#include <memory>
#include <sched.h>

namespace bench {
namespace {
using Clock = std::chrono::steady_clock;
int allowance = -1;

// Use a preallocated slab for internal B+ nodes. Timed loops never call
// the hosted allocator for range records or tree blocks.
template <class T> class Blocks {
    std::unique_ptr<T[]> memory_;
    T *free_{};

  public:
    T *take() {
        if (!allowance)
            return nullptr;
        if (allowance > 0)
            --allowance;
        if (!memory_) {
            memory_ = std::make_unique_for_overwrite<T[]>(8192);
            for (unsigned i = 0; i < 8192; ++i)
                put(&memory_[i]);
        }
        auto *block = free_;
        require(block != nullptr, "benchmark pool exhausted");
        free_ = free_->parent;
        return block;
    }

    void put(T *b) {
        b->parent = free_;
        free_ = b;
    }
};

template <unsigned N> struct Leaf {
    template <class T> using Index = Packed<T, N>;
};

template <unsigned N, bool Search, bool Chunked = false> struct Fan {
    template <class T> using Index = BPlus<T, N, Search, Blocks, Chunked>;
};

template <template <class> class Index, unsigned Cache = 1> class Trial {
    struct Area {
        u64 begin, end;
        u64 attributes[7];
        Area *previous, *next;
        [[no_unique_address]] typename Index<Area>::Hook hook;
    };

    using Table = Index<Area>;

    Table table_;
    std::unique_ptr<Area[]> pool_;
    Area *cache_[Cache]{};
    usize count_{};
    usize peak_count_{};
    usize peak_bytes_{};

    Area *lookup(u64 va) {
        for (unsigned i = 0; i < Cache; ++i) {
            auto *hit = cache_[i];
            if (hit && va - hit->begin < hit->end - hit->begin)
                return hit;
        }
        auto *value = table_.lookup(va);
        if (value) {
            for (unsigned i = Cache - 1; i > 0; --i)
                cache_[i] = cache_[i - 1];
            cache_[0] = value;
        }
        return value;
    }

    template <bool Check> u64 apply(const Step &s) {
        auto *node = &pool_[s.slot];
        switch (s.op) {
        case Op::lookup:
        case Op::lower: {
            auto *p = s.op == Op::lookup ? lookup(s.a) : table_.lower(s.a);
            return p ? p->begin : 0;
        }
        case Op::gap:
            return table_.find({s.a, s.b, s.c, s.d});
        case Op::insert: {
            node->begin = s.a;
            node->end = s.b;
            const auto ok = table_.insert(node);
            if constexpr (Check) {
                if (ok && ++count_ > peak_count_) {
                    peak_count_ = count_;
                    peak_bytes_ = sizeof(table_) + sizeof(cache_) + count_ * sizeof(Area) +
                                  extra_storage(table_);
                }
            }
            return ok;
        }
        case Op::erase:
            if constexpr (Check)
                --count_;
            for (auto &p : cache_)
                if (p == node)
                    p = nullptr;
            table_.erase(node);
            break;
        case Op::resize:
            table_.resize(node, s.b);
            break;
        default:
            throw std::runtime_error("unexpected index operation");
        }
        return 0;
    }

  public:
    explicit Trial(const Workload &work) : pool_(std::make_unique<Area[]>(work.slots)) {
        for (const auto &step : work.setup)
            check(step, false);
        require(table_.valid(), "bad setup");
    }

    ~Trial() {
        while (table_.first())
            table_.erase(table_.first());
    }

    void check(const Step &s, bool structure) {
        auto result = apply<true>(s);
        if (result != s.expected || (structure && !table_.valid()))
            throw std::runtime_error("index mismatch at operation " + std::to_string(u32(s.op)) +
                                     " address " + std::to_string(s.a) + " expected " +
                                     std::to_string(s.expected) + " got " + std::to_string(result));
    }

    static usize validate(const Workload &work, bool exhaustive = false) {
        Trial trial(work);
        unsigned iteration = 0;
        for (const auto &s : work.steps) {
            ++iteration;
            trial.check(s, exhaustive ? s.op >= Op::insert : iteration % 128 == 0);
        }
        require(trial.table_.valid(), "invalid final table");
        return trial.peak_bytes_;
    }

    static void check_promotion(unsigned limit) {
        Table table;
        auto nodes = std::make_unique<Area[]>(limit + 1);
        for (unsigned i = 0; i < limit; ++i) {
            nodes[i].begin = (4 * i + 1) * page_size;
            nodes[i].end = nodes[i].begin + page_size;
            require(table.insert(&nodes[i]), "cannot prepare promotion");
        }
        auto &edit = nodes[limit];
        edit.begin = nodes[1].begin;
        edit.end = nodes[1].end;
        require(!table.insert(&edit) && table.valid(), "overlap at the promotion boundary");
        for (unsigned i = 0; i <= limit; ++i) {
            const auto &hook = nodes[i].hook;
            require(!hook.parent && !hook.child[0] && !hook.child[1] && !hook.summary,
                    "failed edit touched tree links");
        }
        edit.begin = 3 * page_size;
        edit.end = edit.begin + page_size;
        require(table.insert(&edit) && table.valid() && edit.previous == &nodes[0] &&
                    edit.next == &nodes[1],
                "lost insertion point during promotion");
        table.erase(&nodes[0], &nodes[1]);
        require(table.valid() && table.first() == &nodes[2] && nodes[0].next == &edit &&
                    edit.next == &nodes[1],
                "lost detached range");
    }

    static double measure(const Workload &work, unsigned duration) {
        Trial trial(work);
        u64 checksum = 0;
        usize count = 0;
        const auto start = Clock::now();
        const auto until = start + std::chrono::microseconds(duration);
        auto end = start;
        do {
            for (const auto &s : work.steps)
                checksum += trial.apply<false>(s);
            count += work.steps.size();
            end = Clock::now();
        } while (end < until);
        asm volatile("" ::"r"(checksum) : "memory");
        return std::chrono::duration<double, std::nano>(end - start).count() / count;
    }
};

void check_allocation_failure() {
    struct Area {
        u64 begin, end;
        Area *previous, *next;
        Fan<4, false>::Index<Area>::Hook hook;
    };

    using Table = Fan<4, false>::Index<Area>;
    Table table;
    Area items[256]{};
    for (u32 i = 0; i < 256; ++i) {
        auto &entry = items[i];
        entry.begin = (2 * i + 1) * page_size;
        entry.end = entry.begin + page_size;
        for (int n = 0;; ++n) {
            allowance = n;
            if (table.insert(&entry))
                break;
            require(n < 16 && table.valid() && !table.lookup(entry.begin),
                    "mutation on allocation failure");
            for (u32 j = 0; j < i; ++j)
                require(table.lookup(items[j].begin) == &items[j], "lost interval");
        }
    }
    allowance = -1;
    for (auto &item : items)
        table.erase(&item);
    require(table.valid() && !table.first(), "leaked B+ blocks");
}

struct Candidate {
    const char *name;
    usize (*check)(const Workload &, bool);
    double (*run)(const Workload &, unsigned);

    template <class T> static Candidate make(const char *name) {
        return {name, T::validate, T::measure};
    }
};

const Candidate candidates[] = {
    Candidate::make<Trial<List>>("list"),
    Candidate::make<Trial<Flat>>("flat"),
    Candidate::make<Trial<RedBlack>>("rb"),
    Candidate::make<Trial<Fan<4, false>::Index>>("b4-linear"),
    Candidate::make<Trial<Fan<8, false>::Index>>("b8-linear"),
    Candidate::make<Trial<Fan<16, false>::Index>>("b16-linear"),
    Candidate::make<Trial<Fan<32, false>::Index>>("b32-linear"),
    Candidate::make<Trial<Fan<8, true>::Index>>("b8-binary"),
    Candidate::make<Trial<Fan<16, true>::Index>>("b16-binary"),
    Candidate::make<Trial<Fan<32, true>::Index>>("b32-binary"),
    Candidate::make<Trial<Fan<16, false, true>::Index>>("b16-step"),
    Candidate::make<Trial<Fan<32, false, true>::Index>>("b32-step"),
    Candidate::make<Trial<Small<RedBlack, 15>::Table>>("rb-small15"),
    Candidate::make<Trial<Small<RedBlack, 31>::Table>>("rb-small31"),
    Candidate::make<Trial<Small<RedBlack, 63>::Table>>("rb-small63"),
    Candidate::make<Trial<Leaf<31>::Index>>("rb-packed31"),
    Candidate::make<Trial<Leaf<63>::Index>>("rb-packed63"),
    Candidate::make<Trial<Leaf<127>::Index>>("rb-packed127"),
    Candidate::make<Trial<Small<Fan<16, false>::Index, 14>::Table>>("b16-small14"),
    Candidate::make<Trial<Small<Fan<24, false>::Index, 20>::Table>>("b24-small20"),
    Candidate::make<Trial<Small<Fan<32, false>::Index, 24>::Table>>("b32-small24"),
    Candidate::make<Trial<Small<Fan<32, false, true>::Index, 24>::Table>>("b32-small24-step"),
    Candidate::make<Trial<RedBlack, 4>>("rb-cache4"),
    Candidate::make<Trial<Fan<8, false>::Index, 4>>("b8-cache4"),
};

void validate() {
    Trial<Leaf<127>::Index>::check_promotion(127);
    check_allocation_failure();
    auto sample = churn(0x5a29);
    for (const auto &c : candidates) {
        try {
            c.check(sample, true);
        } catch (const std::exception &e) {
            throw std::runtime_error(std::string(c.name) + " " + e.what());
        }
    }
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

void publication() {
    constexpr Record high{Op::open, u64{1} << 33, 0, 0, 0, 0};
    static_assert(high.source == u64{1} << 33);
    constexpr unsigned writers = 8, per_cpu = 512, limit = writers * per_cpu;
    kernel::trace::Buffer<limit> buffer;
    std::barrier start(writers + 1);
    std::jthread jobs[writers];
    for (unsigned i = 0; i < writers; ++i)
        jobs[i] = std::jthread([&, i] {
            start.arrive_and_wait();
            for (u64 j = 0; j < per_cpu; ++j)
                buffer.append({Op::page, i, j, ~j, i + j, j * 3});
        });
    start.arrive_and_wait();
    unsigned next[writers]{};
    unsigned read = 0;
    while (read != limit) {
        auto [data, count, overflow] = buffer.snapshot();
        require(!overflow && count >= read, "inconsistent trace snapshot");
        for (; read < count; ++read) {
            const auto &r = data[read];
            require(r.op == Op::page && r.source < writers && r.a == next[r.source]++ &&
                        r.b == ~r.a && r.c == r.source + r.a && r.d == r.a * 3,
                    "partial trace record");
        }
    }
    for (const auto n : next)
        require(n == per_cpu, "incomplete producer");
    buffer.append({});
    const auto full = buffer.snapshot();
    require(full.overflow && full.count == limit, "trace overflow");
}

void report(const Workload &work, std::mt19937 &random) {
    constexpr auto size = std::size(candidates);
    constexpr unsigned rounds = 9;
    std::array<std::array<double, rounds>, size> results{};
    std::array<usize, size> storage{};
    std::array<unsigned, size> order{};
    std::iota(order.begin(), order.end(), 0);
    for (auto i : order) {
        storage[i] = candidates[i].check(work, false);
        candidates[i].run(work, 500);
    }
    for (unsigned round = 0; round < rounds; ++round) {
        std::shuffle(order.begin(), order.end(), random);
        for (auto i : order)
            results[i][round] = candidates[i].run(work, 3000);
    }
    for (unsigned i = 0; i < size; ++i) {
        auto &values = results[i];
        auto sorted = values;
        std::sort(sorted.begin(), sorted.end());
        std::cout << work.name << ',' << candidates[i].name << ',' << work.peak << ','
                  << work.steps.size() << ',' << storage[i] << ',' << std::fixed
                  << std::setprecision(3) << sorted[rounds / 2];
        for (auto ns : values)
            std::cout << ',' << ns;
        std::cout << '\n';
    }
    std::cout.flush();
}
} // namespace
} // namespace bench

int main(int argc, char **argv) try {
    using namespace bench;
    if (argc == 1) {
        publication();
        validate();
        std::cout << "index model, invariants and allocation failure checks passed\n";
        return 0;
    }
    require(argc == 4, "expected trace boot.xar seed");
    pin();
    const auto seed = std::stoul(argv[3]);
    std::mt19937 random(seed);
    auto sets = recorded(argv[1], argv[2]);
    std::cout << "workload,candidate,peak_ranges,operations,bytes_at_peak,median_ns";
    for (unsigned i = 1; i <= 9; ++i)
        std::cout << ",sample_" << i;
    std::cout << '\n';
    for (const auto &set : sets)
        report(set, random);
    for (auto n : {16, 128, 1024, 4096})
        for (auto name : {"lookup", "gap", "edit", "build"})
            report(synthetic(name, n, seed), random);
    return 0;
} catch (const std::exception &e) {
    std::cerr << "index benchmark failed: " << e.what() << '\n';
    return 1;
}
