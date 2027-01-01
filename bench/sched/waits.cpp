#include "flat.hpp"
#include "index/word_queues.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <random>
#include <span>
#include <string_view>
#include <vector>

namespace {
using namespace kernel::index;
using namespace waits;

void check(bool valid) {
    if (!valid)
        std::abort();
}

u64 stamp() {
    unsigned lo, hi;
    asm volatile("lfence; rdtsc; lfence" : "=a"(lo), "=d"(hi)::"memory");
    return u64(hi) << 32 | lo;
}

// Reproduce the old private bucket and active cancellation index for
// one process. Elide all locks in all four replays.
constexpr usize bucket(u64 key) {
    return ((key ^ 0x10000000dULL) * 0x9e3779b97f4a7c15ULL) >> 57;
}

class Chains {
  public:
    struct alignas(64) Node {
        Links<Node> links, cancel;
        u64 key;
    };

  private:
    List<Node> fifo_[128]{};
    Node *heads_[128]{};
    u64 active_[2]{};

    static Node *match(Node *item, u64 key) {
        while (item && item->key != key)
            item = item->links.next;
        return item;
    }

  public:
    explicit Chains(usize) {}

    Node *find(u64 key) const { return match(fifo_[bucket(key)].first, key); }

    static Node *next(Node &node) { return match(node.links.next, node.key); }

    void push(u64 key, Node &item) {
        item.key = key;
        const auto i = bucket(key);
        fifo_[i].push(item);
        auto &head = heads_[i];
        item.cancel = {nullptr, head};
        if (head)
            head->cancel.previous = &item;
        else
            __atomic_fetch_or(&active_[i / 64], 1ULL << (i % 64), __ATOMIC_RELEASE);
        head = &item;
    }

    void erase(Node &item) {
        const auto i = bucket(item.key);
        fifo_[i].erase(item);
        auto [prev, next] = item.cancel;
        (prev ? prev->cancel.next : heads_[i]) = next;
        if (next)
            next->cancel.previous = prev;
        if (!heads_[i])
            __atomic_fetch_and(&active_[i / 64], ~(1ULL << (i % 64)), __ATOMIC_RELEASE);
        item.cancel = {};
    }

    bool pending() const { return active_[0] || active_[1]; }
};

template <template <class> class Index> struct Embedded {
    struct alignas(64) Node {
        Links<Node> links;
        typename Index<Node>::Hook word_hook;
    };

    WordQueues<Node, Index<Node>> queues;

    explicit Embedded(usize) {}

    Node *find(u64 key) const { return queues.find(key); }

    void take(Node &first, unsigned batch, Node **out) {
        auto *last = &first;
        for (unsigned i = 1; i < batch; ++i)
            last = last->links.next;
        unsigned n{};
        queues.consume(first, *last, [&](Node &item) { out[n++] = &item; });
        check(n == batch);
    }

    void push(u64 key, Node &item) { check(queues.push(key, item)); }

    void erase(Node &item) { queues.erase(item); }

    bool pending() const { return queues.pending(); }
};

// A favorable lower bound for external records. All storage is ready
// before the timed part. First and last user still take and return a cell.
class Pooled {
    struct Record;

  public:
    struct alignas(64) Node {
        Links<Node> links;
        Record *record{};
    };

  private:
    struct Record {
        WaitTree<Record>::Hook word_hook;
        List<Node> fifo;
        Record *free{};
    };

    WaitTree<Record> tree_;
    std::vector<Record> slots_;
    Record *free_{};

  public:
    explicit Pooled(usize keys) : slots_(keys) {
        for (auto &slot : slots_) {
            slot.free = free_;
            free_ = &slot;
        }
    }

    Node *find(u64 key) const {
        auto *rec = tree_.find(key);
        return rec ? rec->fifo.first : nullptr;
    }

    static Node *next(Node &node) { return node.links.next; }

    void push(u64 key, Node &item) {
        if (free_) {
            item.record = tree_.insert(key, *free_);
            if (item.record == free_)
                free_ = free_->free;
        } else
            item.record = tree_.find(key);
        check(item.record);
        item.record->fifo.push(item);
    }

    void erase(Node &item) {
        auto &rec = *item.record;
        rec.fifo.erase(item);
        if (!rec.fifo.first) {
            tree_.erase(rec);
            rec.free = free_;
            free_ = &rec;
        }
        item.record = nullptr;
    }

    bool pending() const { return tree_.pending(); }
};

struct Case {
    const char *name;
    usize keys;
    unsigned depth{1};

    enum Distribution { dense, sparse, skew, chains, cluster, shrink, staggered } distribution{};
};

struct Trace {
    Case spec;
    std::vector<u64> keys;
    std::vector<usize> order, requests;

    explicit Trace(Case test) : spec(test), order(test.keys * test.depth), requests(8192) {
        using enum Case::Distribution;
        std::mt19937_64 random(0x58434f5245 + test.keys);
        const auto kind = test.distribution;
        for (u64 i = 1; keys.size() < 2 * test.keys; ++i) {
            auto key = 0x2000000ULL + i * 4;
            if (kind == sparse || kind == staggered)
                key += ((i * 0x9e3779b9ULL) & 0xffffff) << 16;
            if ((kind == chains && bucket(key)) ||
                (kind == cluster && (mix(key) & (2 * test.keys - 1))))
                continue;
            keys.push_back(key);
        }
        // Both halves span the same address range. The miss half
        // must not degenerate into repeated visits to one tree edge.
        std::ranges::shuffle(keys, random);
        std::iota(order.begin(), order.end(), usize{});
        std::ranges::shuffle(order, random);
        for (auto &i : requests) {
            i = random() % order.size();
            if (kind == skew && random() % 10)
                i %= 4;
            if (kind == staggered && (random() & 1))
                i %= 31;
            if (kind == shrink)
                i = 0;
        }
    }
};

struct Samples {
    std::vector<u64> ticks;
    u64 total{};

    void report(const char *index, Case test, const char *operation, usize count) {
        std::ranges::sort(ticks);
        auto rank = [&](usize p) { return ticks[(ticks.size() * p + 999) / 1000 - 1]; };
        std::printf("%s,%s,%zu,%u,%s,%zu,%.2f,%lu,%lu,%lu,%lu,%lu\n", index, test.name, test.keys,
                    test.depth, operation, ticks.size(), double(total) / count, rank(500),
                    rank(950), rank(990), rank(999), ticks.back());
    }
};

template <bool clocked, class F> void measure(Samples &out, std::span<const usize> trace, F op) {
    const auto begin = stamp();
    for (const auto i : trace) {
        if constexpr (clocked) {
            const auto first = stamp();
            op(i);
            out.ticks.push_back(stamp() - first);
        } else
            op(i);
    }
    if constexpr (!clocked)
        out.total += stamp() - begin;
}

template <class Backend> u64 replay(const char *name, const Trace &trace) {
    using Node = typename Backend::Node;
    const auto test = trace.spec;
    const auto count = trace.order.size();
    const usize repeats = std::max(usize{1}, usize{4096} / count);
    std::vector<Node> items(count);
    std::array<Samples, 6> times;
    const auto &keys = trace.keys;
    u64 sum{};
    const auto run = [&]<bool clocked>() {
        Backend index(test.keys);
        auto put = [&](usize i) { index.push(keys[i % test.keys], items[i]); };
        auto cancel = [&](usize i) { index.erase(items[i]); };
        const auto &order = trace.order;
        for (usize round = 0; round < repeats; ++round) {
            measure<clocked>(times[0], order, put);
            if (!round) {
                const bool shrink = test.distribution == Case::shrink;
                if (shrink)
                    for (usize i = 1; i < count; ++i)
                        cancel(i);
                measure<clocked>(times[1], trace.requests, [&](usize i) {
                    auto *item = index.find(keys[i % test.keys]);
                    check(item);
                    sum += usize(item - items.data());
                });
                measure<clocked>(times[2], trace.requests, [&](usize i) {
                    check(!index.find(keys[i % test.keys + test.keys]));
                });
                measure<clocked>(times[3], trace.requests, [&](usize i) {
                    cancel(i);
                    put(i);
                });
                const auto batch = std::min(8u, test.depth);
                measure<clocked>(times[4], trace.requests, [&](usize i) {
                    auto key = keys[i % test.keys];
                    auto *node = index.find(key);
                    Node *taken[8];
                    check(node);
                    if constexpr (requires { index.take(*node, batch, taken); })
                        index.take(*node, batch, taken);
                    else
                        for (unsigned n = 0; n < batch; ++n) {
                            check(node);
                            taken[n] = node;
                            auto *next = n + 1 < batch ? index.next(*node) : nullptr;
                            index.erase(*node);
                            node = next;
                        }
                    for (unsigned n = 0; n < batch; ++n) {
                        sum = sum * 31 + usize(taken[n] - items.data());
                        index.push(key, *taken[n]);
                    }
                });
                if (shrink)
                    for (usize i = 1; i < count; ++i)
                        put(i);
            }
            measure<clocked>(times[5], order, cancel);
            check(!index.pending());
        }
    };
    for (auto &sample : times)
        sample.ticks.reserve(std::max(repeats * count, trace.requests.size()));
    run.template operator()<false>();
    run.template operator()<true>();
    {
        const char *ops[] = {"register",
                             "hit",
                             "miss",
                             "cancel_requeue",
                             test.depth > 1 ? "batch_requeue" : "wake1_requeue",
                             "cancel"};
        for (unsigned i = 0; i < times.size(); ++i)
            times[i].report(name, test, ops[i], times[i].ticks.size());
    }
    return sum;
}
} // namespace

int main(int argc, char **argv) {
    using enum Case::Distribution;
    std::puts("index,case,keys,depth,operation,samples,ticks,p50,p95,p99,p999,max");
    const bool held = argc >= 2 && std::string_view(argv[1]) == "unseen";
    const bool reverse = argc >= 2 && std::string_view(argv[argc - 1]) == "reverse";
    for (Case test : std::initializer_list<Case>{{"single", 1},
                                                 {"small", 8},
                                                 {"dense", 128},
                                                 {"many", 4096},
                                                 {"sparse", 4096, 1, sparse},
                                                 {"hot", 1, 2048},
                                                 {"skew", 512, 8, skew},
                                                 {"collide", 512, 1, chains},
                                                 {"cluster", 512, 1, cluster},
                                                 {"after", 4096, 1, shrink},
                                                 {"unseen", 769, 5, staggered}}) {
        if (held != (test.distribution == staggered))
            continue;
        const Trace trace(test);
        auto drivers =
            std::array{+[](const Trace &t) { return replay<Chains>("chains", t); },
                       +[](const Trace &t) { return replay<Embedded<Flat>>("flat", t); },
                       +[](const Trace &t) { return replay<Embedded<WaitTree>>("avl", t); },
                       +[](const Trace &t) { return replay<Pooled>("pool", t); }};
        if (reverse)
            std::ranges::reverse(drivers);
        const auto first = drivers.front()(trace);
        for (auto run : std::span(drivers).subspan(1))
            check(run(trace) == first);
    }
}
