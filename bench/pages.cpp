#include "../kernel/cap/handles.hpp"
#include "../kernel/index/shared.hpp"
#include "../kernel/index/slots.hpp"
#include "../kernel/diag/trace.hpp"
#include <xc/detail/bytes.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <numeric>
#include <random>
#include <sched.h>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>

namespace bench {
namespace {
using namespace xc;
using kernel::Slots;
using Clock = std::chrono::steady_clock;
using Random = std::mt19937_64;
constexpr unsigned frame_count = 1u << 20;

void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

static_assert(sizeof(Slots<48>) == sizeof(u64));
static_assert(sizeof(Slots<96>) == 3 * sizeof(u64));

template <unsigned N, bool Full> void check_slots(Random &random) {
    Slots<N, Full> table;
    std::set<unsigned> model;
    if constexpr (Full)
        for (unsigned i = 0; i < N; ++i)
            model.insert(i);
    const auto first = [&] { return model.empty() ? N : *model.begin(); };
    require(!table.give(N) && !table.erase(N) && !table.contains(N), "slot bounds");
    for (unsigned step = 0; step < 20000; ++step) {
        const auto i = unsigned(random() % N);
        if (step % 4 == 0) {
            const auto actual = table.take();
            require(actual == first(), "slot order");
            model.erase(actual);
        } else if (step % 4 == 1) {
            require(table.erase(i) == bool(model.erase(i)), "duplicate slot removal");
        } else {
            require(table.give(i) == model.insert(i).second, "duplicate slot release");
        }
        require(table.first() == first() && table.contains(i) == model.contains(i),
                "slot summary mismatch");
    }
    auto copy = table;
    auto it = model.begin();
    copy.each([&](unsigned i) {
        require(it != model.end() && *it == i && copy.erase(i), "available slot enumeration");
        ++it;
    });
    require(it == model.end() && copy.take() == N, "unvisited available slot");
    unsigned occupied = 0;
    table.allocated([&](unsigned i) {
        require(!model.contains(i) && table.give(i), "allocated slot enumeration");
        ++occupied;
    });
    require(occupied == N - model.size(), "unvisited allocated slot");
    for (unsigned i = 0; i < N; ++i)
        require(table.take() == i, "dense slot order");
    require(table.take() == N, "full slot table");
}

// Model the direct map and the kernel's zero-on-allocation contract without
// calling the hosted allocator in the timed path. Physical zero is reserved.
class Arena {
    struct alignas(page_size) Page {
        u64 entries[page_size / sizeof(u64)];
    };

    static constexpr unsigned limit = 8192;
    static inline auto storage_ = std::make_unique_for_overwrite<Page[]>(limit);
    static inline unsigned unused_[limit];
    static inline bool live_[limit];
    static inline unsigned extent_ = 1;
    static inline unsigned used_{}, reusable_{};

  public:
    struct Batch {
        void add(u64 pa) { Arena::release(pa); }
    };

    static inline int budget = -1;

    [[gnu::noinline]] static u64 allocate() {
        if (!budget || (!reusable_ && extent_ == limit))
            return 0;
        if (budget > 0)
            --budget;
        auto id = reusable_ ? unused_[--reusable_] : extent_++;
        if (live_[id])
            std::abort();
        live_[id] = true;
        ++used_;
        detail::fill_bytes(storage_[id].entries, 0, page_size);
        return id * page_size;
    }

    static u64 *data(u64 pa) { return storage_[pa / page_size].entries; }

    [[gnu::noinline]] static void release(u64 pa) {
        const auto id = pa / page_size;
        if (!pa || pa % page_size || id >= extent_ || !live_[id])
            std::abort();
        live_[id] = false;
        --used_;
        unused_[reusable_++] = unsigned(id);
    }

    static unsigned used() { return used_; }
};

using Node = UniqueResource<u64, Arena::release>;

// The original region used ordered chunks with 510 page addresses each.
class Chunks {
    u64 head_{};

  public:
    Chunks() = default;
    Chunks(const Chunks &) = delete;
    Chunks &operator=(const Chunks &) = delete;

    ~Chunks() {
        while (head_) {
            const auto pa = head_;
            auto *block = Arena::data(pa);
            head_ = block[0];
            for (unsigned i = 2; i < 512; ++i)
                if (block[i])
                    Arena::release(block[i]);
            Arena::release(pa);
        }
    }

    u64 frame(u64 page, u64 capacity, bool allocate) {
        if (page >= capacity)
            return 0;
        constexpr unsigned size = 510;
        auto *link = &head_;
        while (*link && Arena::data(*link)[1] < page / size)
            link = Arena::data(*link);
        Node node;
        if (!*link || Arena::data(*link)[1] != page / size) {
            if (!allocate)
                return 0;
            node.reset(Arena::allocate());
            if (!node)
                return 0;
            auto *block = Arena::data(node.get());
            block[0] = *link;
            block[1] = page / size;
        }
        auto &pa = Arena::data(node ? node.get() : *link)[2 + page % size];
        if (!pa && allocate)
            pa = Arena::allocate();
        if (node && pa)
            *link = node.release();
        return pa;
    }
};

// Fixed hash buckets with paged overflow. Each block holds 255 linearly
// probed (index, frame) pairs and stops accepting inserts at 75% load.
template <unsigned Buckets> class Hashed {
    u64 heads_[Buckets]{};
    static constexpr unsigned capacity = 255;

  public:
    Hashed() = default;
    Hashed(const Hashed &) = delete;
    Hashed &operator=(const Hashed &) = delete;

    ~Hashed() {
        for (auto head : heads_) {
            while (head) {
                const auto pa = head;
                auto *block = Arena::data(pa);
                head = block[0];
                for (unsigned i = 3; i < 512; i += 2)
                    if (block[i])
                        Arena::release(block[i]);
                Arena::release(pa);
            }
        }
    }

    u64 frame(u64 page, u64 length, bool allocate) {
        if (page >= length)
            return 0;
        auto hash = page * 0x9e3779b97f4a7c15ull;
        auto *link = &heads_[(hash >> 56) % Buckets];
        const auto start = unsigned(hash >> 24) % capacity;
        while (*link) {
            auto *block = Arena::data(*link);
            auto i = start;
            while (block[3 + i * 2]) {
                if (block[2 + i * 2] == page)
                    return block[3 + i * 2];
                i = i + 1 == capacity ? 0 : i + 1;
            }
            if (block[1] < 191) {
                if (!allocate)
                    return 0;
                const auto pa = Arena::allocate();
                if (pa) {
                    block[2 + i * 2] = page;
                    block[3 + i * 2] = pa;
                    ++block[1];
                }
                return pa;
            }
            link = block;
        }
        if (!allocate)
            return 0;
        Node node{Arena::allocate()};
        if (!node)
            return 0;
        const auto pa = Arena::allocate();
        if (!pa)
            return 0;
        auto *block = Arena::data(node.get());
        block[1] = 1;
        block[2 + start * 2] = page;
        block[3 + start * 2] = pa;
        *link = node.release();
        return pa;
    }
};

template <unsigned Inline> using Radix = kernel::index::Pages<Arena, Inline, 0>;
using Published = kernel::index::SharedPages<Arena>;
template <unsigned Bits> using Adaptive = kernel::index::Pages<Arena, 2, Bits>;

template <class Index> void check_pages() {
    for (const u64 length : {1ull, 2ull, 3ull, 144ull, 511ull, 512ull, 513ull, 1024ull, 1025ull,
                             1ull << 19, (1ull << 19) + 1, 1ull << 25, 1ull << 35}) {
        Index table;
        std::vector<std::pair<u64, u64>> live;
        require(!table.frame(length, length, true) && !table.frame(0, 0, true), "page bounds");
        for (const u64 page : std::array<u64, 12>{length - 1, 0, 1, 2, 510, 511, 512, 1024, 1025,
                                                  1ull << 18, 1ull << 27, length / 2}) {
            if (page >= length || std::any_of(live.begin(), live.end(),
                                              [=](auto pair) { return pair.first == page; }))
                continue;
            require(!table.frame(page, length, false), "page alias before fault");
            const auto used = Arena::used();
            // Fail every allocation along a missing path, then allow it.
            for (int n = 0;; ++n) {
                Arena::budget = n;
                const auto pa = table.frame(page, length, true);
                if (pa) {
                    live.emplace_back(page, pa);
                    break;
                }
                require(n <= 6 && !table.frame(page, length, false) && Arena::used() == used,
                        "failed page transaction");
                for (const auto &[key, value] : live)
                    require(table.frame(key, length, false) == value, "lost page on failure");
            }
            Arena::budget = -1;
        }
        for (const auto &[page, pa] : live)
            require(table.frame(page, length, false) == pa && table.frame(page, length, true) == pa,
                    "inconsistent shared frame");
    }
    require(!Arena::used(), "pages leaked on destruction");
}

template <unsigned Bits> void check_splits() {
    constexpr u64 size = 1ull << 35;
    Adaptive<Bits> index;
    std::vector<std::pair<u64, u64>> live;
    const auto check = [&] {
        for (const auto &[page, pa] : live)
            require(index.frame(page, size, false) == pa, "frame changed by split");
    };
    ScopeExit reset{[] { Arena::budget = -1; }};
    unsigned splits = 0;
    for (u64 i = 0; live.size() < 4096; ++i) {
        // Force the first split to skip several shared high digits, then
        // add pages with other prefixes and split child leaves as well.
        const auto page = i * 104729 % size;
        if (live.size() < 384 && page * 0x9e3779b97f4a7c15ull >> 58)
            continue;
        const auto before = Arena::used();
        require(!index.frame(page, size, false), "page unexpectedly present");
        for (int n = 0;; ++n) {
            Arena::budget = n;
            const auto pa = index.frame(page, size, true);
            if (pa) {
                if (n > 2)
                    ++splits;
                live.emplace_back(page, pa);
                break;
            }
            require(n <= (1 << Bits) && !index.frame(page, size, false) && Arena::used() == before,
                    "partial sparse split");
            if (n)
                check();
        }
    }
    require(splits >= 2 && !index.frame(live.front().first, size + 1, true), "sparse shape");
    check();
}

void validate() {
    Random random(82367);
    check_slots<1, true>(random);
    check_slots<16, true>(random);
    check_slots<48, true>(random);
    check_slots<64, true>(random);
    check_slots<65, true>(random);
    check_slots<96, true>(random);
    check_slots<4096, false>(random);
    check_slots<4097, true>(random);
    check_slots<frame_count, false>(random);
    check_pages<Chunks>();
    check_pages<Hashed<1>>();
    check_pages<Hashed<8>>();
    check_pages<Radix<1>>();
    check_pages<Radix<2>>();
    check_pages<Radix<8>>();
    check_pages<Adaptive<2>>();
    check_pages<Adaptive<3>>();
    check_pages<Adaptive<4>>();
    check_pages<Published>();
    check_splits<2>();
    check_splits<3>();
    check_splits<4>();
    require(!Arena::used(), "sparse page leak");
}

struct Sample {
    usize bytes;
    double ns;
};

constexpr unsigned warmup = 500;

template <class F> double measure(unsigned us, usize operations, F once) {
    const auto start = Clock::now();
    const auto end = start + std::chrono::microseconds(us);
    // Avoid measuring a clock read per operation in tiny page lifecycles.
    const auto batches = std::max(usize(1), 512 / operations);
    usize count = 0;
    u64 sum = 0;
    auto now = start;
    do {
        for (usize i = 0; i < batches; ++i) {
            asm volatile("" ::: "memory");
            sum += once();
        }
        count += operations * batches;
        now = Clock::now();
    } while (now < end);
    asm volatile("" : : "r"(sum) : "memory");
    return std::chrono::duration<double, std::nano>(now - start).count() / double(count);
}

template <class Work> struct Candidate {
    const char *name;
    Sample (*run)(const Work &, unsigned);
};

template <class Work>
void compare(const Work &work, const std::vector<Candidate<Work>> &trials, Random &random) {
    constexpr unsigned rounds = 9;
    std::vector<std::array<double, rounds>> samples(trials.size());
    std::vector<usize> bytes(trials.size());
    std::vector<unsigned> order(trials.size());
    std::iota(order.begin(), order.end(), 0);
    for (auto i : order)
        bytes[i] = trials[i].run(work, warmup).bytes;
    for (unsigned j = 0; j < rounds; ++j) {
        std::shuffle(order.begin(), order.end(), random);
        for (auto i : order)
            samples[i][j] = trials[i].run(work, 3000).ns;
    }
    for (usize i = 0; i < trials.size(); ++i) {
        auto sorted = samples[i];
        std::sort(sorted.begin(), sorted.end());
        std::cout << work.name << ',' << trials[i].name << ',' << work.ops.size() << ',' << bytes[i]
                  << ',' << std::fixed << std::setprecision(3) << sorted[rounds / 2];
        for (auto ns : samples[i])
            std::cout << ',' << ns;
        std::cout << '\n';
    }
    std::cout.flush();
}

template <unsigned N> class Scan {
    bool free_[N]{};

  public:
    unsigned take() {
        for (unsigned i = 0; i < N; ++i) {
            if (free_[i]) {
                free_[i] = false;
                return i;
            }
        }
        return N;
    }

    void give(unsigned i) { free_[i] = true; }
};

// A stack gives constant time allocation at the cost of the lowest-first
// rule and a successor per slot. Use the narrowest useful link type.
template <unsigned N> class Stack {
    using Link = std::conditional_t<(N < 256), u8, std::conditional_t<(N < 65536), u16, u32>>;
    Link next_[N]{};
    Link top_ = N;

  public:
    unsigned take() {
        const auto slot = top_;
        if (slot < N)
            top_ = next_[slot];
        return slot;
    }

    void give(unsigned i) {
        next_[i] = top_;
        top_ = Link(i);
    }
};

// Original physical allocator. Remember a lower bound on the first
// nonempty word and walk forward through any intervening holes.
template <unsigned N> class WordScan {
    static constexpr unsigned count = (N + 63) / 64;
    u64 words_[count]{};
    unsigned first_ = count;

  public:
    unsigned take() {
        while (first_ < count && !words_[first_])
            ++first_;
        if (first_ == count)
            return N;
        auto &word = words_[first_];
        const auto i = first_ * 64 + unsigned(__builtin_ctzll(word));
        word &= word - 1;
        return i;
    }

    void give(unsigned i) {
        words_[i / 64] |= 1ull << (i % 64);
        first_ = std::min(first_, i / 64);
    }
};

// Keep a lower-bound hint in addition to the bitmap summary. Its benefit
// depends on how often consecutive takes hit the same word.
template <unsigned N> class Hinted {
    static constexpr unsigned count = (N + 63) / 64;
    Slots<count, false> nonempty_;
    unsigned hint_{};
    u64 available_[count]{};

  public:
    unsigned take() {
        if (!available_[hint_]) [[unlikely]] {
            auto i = nonempty_.first();
            if (i == count)
                return N;
            hint_ = i;
        }
        auto &word = available_[hint_];
        const auto index = hint_ * 64 + unsigned(__builtin_ctzll(word));
        word &= word - 1;
        if (!word)
            nonempty_.erase(hint_);
        return index;
    }

    void give(unsigned index) {
        const auto i = index / 64;
        if (!available_[i]) {
            nonempty_.give(i);
            hint_ = std::min(hint_, i);
        }
        available_[i] |= 1ull << (index % 64);
    }
};

struct SlotWork {
    struct Operation {
        unsigned id;
        bool release;
    };

    std::string name;
    std::vector<unsigned> available;
    std::vector<Operation> ops;

    explicit SlotWork(std::string label, unsigned count = 0)
        : name(std::move(label)), available(count) {
        std::iota(available.begin(), available.end(), 0);
    }

    void take(unsigned i) { ops.push_back({i, false}); }

    void give(unsigned i) { ops.push_back({i, true}); }
};

// Each record gives the lowest free offset within one bank. Synthesize
// occupancy changes consistent with each observation using LIFO releases.
// One full-table attempt (id == capacity) remains an unsuccessful take.
SlotWork handle_work(const std::vector<unsigned> &indices, unsigned capacity) {
    SlotWork work("handles-profile", capacity);
    unsigned used = 0;
    for (auto i : indices) {
        require(i <= capacity, "handle index");
        while (used < i)
            work.take(used++);
        while (used > i)
            work.give(--used);
        work.take(used);
        if (used < capacity)
            ++used;
    }
    while (used)
        work.give(--used);
    return work;
}

SlotWork slots(unsigned count, Random &random) {
    SlotWork work("slots-" + std::to_string(count), count);
    const auto full = count * 7 / 8;
    for (unsigned i = 0; i < full; ++i)
        work.take(i);
    for (unsigned i = 0; i < 4096; ++i) {
        const auto id = unsigned(random() % full);
        work.give(id);
        work.take(id);
    }
    for (auto i = full; i; --i)
        work.give(i - 1);
    return work;
}

SlotWork frames(const std::string &name, unsigned count, unsigned stride, unsigned start) {
    SlotWork work("frames-" + name);
    for (unsigned i = 0; i < count; ++i) {
        work.available.push_back(start + i * stride);
        work.take(i);
    }
    for (auto i = count; i; --i)
        work.give(i - 1);
    return work;
}

template <unsigned N, class Table> Sample slot_trial(const SlotWork &work, unsigned us) {
    auto table = std::make_unique<Table>();
    for (auto i = work.available.rbegin(); i != work.available.rend(); ++i)
        table->give(*i);
    std::vector<unsigned> slots(work.available.size() + 1);
    if (us == warmup) {
        std::set<unsigned> free(work.available.begin(), work.available.end());
        for (auto [id, release] : work.ops) {
            if (release) {
                require(free.insert(slots[id]).second, "duplicate slot release in workload");
                table->give(slots[id]);
            } else {
                auto i = table->take();
                if constexpr (!std::is_same_v<Table, Stack<N>>)
                    require(i == (free.empty() ? N : *free.begin()), "wrong allocation order");
                require(i == N ? free.empty() && id == work.available.size() : free.erase(i) == 1,
                        "wrong slot allocation");
                slots[id] = i;
            }
        }
        require(free.size() == work.available.size(), "unreleased logical slot");
    }
    const auto ns = measure(us, work.ops.size(), [&] {
        u64 value = 0;
        for (auto [id, release] : work.ops) {
            if (release) {
                table->give(slots[id]);
            } else {
                auto i = table->take();
                slots[id] = i;
                value += i;
            }
        }
        return value;
    });
    return {sizeof(Table), ns};
}

template <unsigned N> void compare_slots(const SlotWork &work, Random &random) {
    std::vector<Candidate<SlotWork>> candidates;
    if constexpr (N <= 4096)
        candidates.push_back({"scan", slot_trial<N, Scan<N>>});
    candidates.push_back({"freelist", slot_trial<N, Stack<N>>});
    candidates.push_back({"word-scan", slot_trial<N, WordScan<N>>});
    candidates.push_back({"bitmap", slot_trial<N, Slots<N, false>>});
    if constexpr (N > 64)
        candidates.push_back({"bitmap-hint", slot_trial<N, Hinted<N>>});
    compare(work, candidates, random);
}

struct PageWork {
    struct Probe {
        unsigned region;
        u64 page, size;
    };

    std::string name;
    std::vector<Probe> ops;
    unsigned regions = 1;
    std::vector<Probe> setup{};
};

struct Profile {
    SlotWork handles;
    PageWork pages;
};

Profile read_trace(const char *path) {
    using namespace kernel::trace;
    std::ifstream file(path, std::ios::binary);
    Header header;
    file.read(reinterpret_cast<char *>(&header), sizeof(header));
    require(file && !std::memcmp(header.signature, "XCTRACE", 7) && header.size == sizeof(Record) &&
                header.count <= 65536,
            "trace header");
    std::vector<unsigned> handles;
    unsigned capacity = 0;
    PageWork pages{"pages-profile", {}};
    std::vector<u64> lengths;
    for (unsigned i = 0; i < header.count; ++i) {
        Record r;
        file.read(reinterpret_cast<char *>(&r), sizeof(r));
        require(bool(file), "truncated trace");
        if (r.op == Op::handle) {
            // The earlier banked and single-table traces used groups
            // of six and forty-eight entries respectively.
            require((r.b == kernel::HandleTable::width || r.b == 6 || r.b == 48) &&
                        (!capacity || r.b == capacity) && r.a <= r.b,
                    "invalid trace handle");
            capacity = unsigned(r.b);
            handles.push_back(unsigned(r.a));
        } else if (r.op == Op::page) {
            require(r.a < r.b, "invalid trace page");
            // The trace has no region IDs. Coalesce objects of equal size
            // and preserve the observed order of (page, size) requests.
            const auto match = std::find(lengths.begin(), lengths.end(), r.b);
            const auto id = unsigned(match - lengths.begin());
            if (match == lengths.end())
                lengths.push_back(r.b);
            pages.ops.push_back({id, r.a, r.b});
        }
    }
    require(!handles.empty() && !pages.ops.empty(), "empty trace");
    pages.regions = unsigned(lengths.size());
    std::cerr << "profile handle requests=" << handles.size()
              << " shared pages=" << pages.ops.size() << " region sizes=" << pages.regions << '\n';
    return {handle_work(handles, capacity), std::move(pages)};
}

PageWork data_set(std::string name, u64 length, unsigned touched, unsigned run, Random &random) {
    PageWork work{std::move(name), {}};
    for (unsigned i = 0; i < touched;) {
        const auto base = length == touched ? i : random() % (length / run) * run;
        for (unsigned j = 0; j < run; ++j, ++i)
            work.ops.push_back({0, base + j, length});
    }
    return work;
}

template <class Index, bool Cold> Sample page_trial(const PageWork &work, unsigned us) {
    require(!Arena::used(), "page arena still in use");
    auto run = [&](Index *regions) {
        u64 result = 0;
        for (auto [id, page, size] : work.ops)
            result += regions[id].frame(page, size, true);
        return result;
    };
    usize bytes;
    double ns;
    {
        auto indices = std::make_unique<Index[]>(work.regions);
        std::map<std::pair<unsigned, u64>, u64> pages;
        std::set<u64> frames;
        for (auto [id, page, size] : work.setup.empty() ? work.ops : work.setup) {
            auto pa = indices[id].frame(page, size, true);
            require(pa && indices[id].frame(page, size, false) == pa, "page insertion");
            const auto [it, added] = pages.emplace(std::pair{id, page}, pa);
            require(added == frames.insert(pa).second && it->second == pa,
                    "shared pages incorrectly aliased");
        }
        if (us == warmup)
            for (auto [id, page, size] : work.ops)
                require(indices[id].frame(page, size, false) == pages.at({id, page}),
                        "unstable shared page");
        bytes = sizeof(Index) * work.regions + (Arena::used() - pages.size()) * page_size;
        if constexpr (!Cold)
            ns = measure(us, work.ops.size(), [&] { return run(indices.get()); });
    }
    if constexpr (Cold) {
        require(work.regions == 1, "invalid cold trial");
        ns = measure(us, work.ops.size(), [&] {
            Index index;
            return run(&index);
        });
    }
    require(!Arena::used(), "leaked page");
    return {bytes, ns};
}

template <bool Cold> void compare_pages(const PageWork &work, Random &random) {
    compare<PageWork>(
        work,
        {
            {"chunks-510", page_trial<Chunks, Cold>},
            {"hash-1", page_trial<Hashed<1>, Cold>},
            {"hash-8", page_trial<Hashed<8>, Cold>},
            {"radix-1", page_trial<Radix<1>, Cold>},
            {"radix-2", page_trial<Radix<2>, Cold>},
            {"radix-8", page_trial<Radix<8>, Cold>},
            {"adaptive-4", page_trial<Adaptive<2>, Cold>},
            {"adaptive-8", page_trial<Adaptive<3>, Cold>},
            {"adaptive-16", page_trial<Adaptive<4>, Cold>},
            {"published-8", page_trial<kernel::index::SharedPages<Arena, 8>, Cold>},
            {"published-16", page_trial<Published, Cold>},
            {"published-wide", page_trial<kernel::index::SharedPages<Arena, 16, 12, 2>, Cold>},
        },
        random);
}

void benchmark(const Profile &profile, Random &random) {
    std::cout << "workload,candidate,operations,index_bytes,median_ns";
    for (unsigned i = 1; i <= 9; ++i)
        std::cout << ",sample_" << i;
    std::cout << '\n';
    auto generator = random;
    if (profile.handles.available.size() == kernel::HandleTable::width)
        compare_slots<kernel::HandleTable::width>(profile.handles, random);
    else if (profile.handles.available.size() == 6)
        compare_slots<6>(profile.handles, random);
    else
        compare_slots<48>(profile.handles, random);
    compare_slots<16>(slots(16, generator), random);
    compare_slots<96>(slots(96, generator), random);
    compare_slots<4096>(slots(4096, generator), random);
    // A populated stretch below a large reserved hole. Return one random
    // frame at a time and immediately allocate its replacement.
    auto reuse = slots(4096, generator);
    reuse.name = "frames-reuse";
    for (auto &i : reuse.available)
        i += 256;
    compare_slots<frame_count>(reuse, random);
    compare_slots<frame_count>(frames("dense", 8192, 1, 256), random);
    compare_slots<frame_count>(frames("sparse", 128, 8192, 256), random);
    compare_slots<frame_count>(frames("ends", 2, frame_count - 2, 1), random);
    compare_pages<false>(profile.pages, random);
    for (auto work : {data_set("one", 1, 1, 1, generator), data_set("two", 2, 2, 2, generator),
                      data_set("tmpfs", 144, 144, 144, generator),
                      data_set("dense", 4096, 4096, 4096, generator),
                      data_set("sparse", 1ull << 35, 768, 1, generator),
                      data_set("clustered", 1ull << 35, 4096, 64, generator)}) {
        const auto name = work.name;
        work.name = "build-" + name;
        compare_pages<true>(work, random);
        work.setup = std::move(work.ops);
        work.name = "lookup-" + name;
        work.ops.resize(4096);
        for (auto &op : work.ops)
            op = work.setup[generator() % work.setup.size()];
        compare_pages<false>(work, random);
    }
}

void pin() {
    cpu_set_t set;
    CPU_ZERO(&set);
    require(!sched_getaffinity(0, sizeof(set), &set), "cannot read CPU affinity");
    const auto *selected = std::getenv("XCORE_BENCH_CPU");
    const auto cpu = selected ? std::stoi(selected) : sched_getcpu();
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
    if (argc == 1) {
        validate();
        std::cout << "slot, shared-page and allocation rollback checks passed\n";
        return 0;
    }
    require(argc == 3, "expected trace seed");
    pin();
    Random random(std::stoull(argv[2]));
    benchmark(read_trace(argv[1]), random);
    return 0;
} catch (const std::exception &e) {
    std::cerr << "page benchmark failed: " << e.what() << '\n';
    return 1;
}
