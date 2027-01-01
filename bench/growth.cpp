#include "task/process.hpp"
#include "task/storage.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string_view>
#include <vector>

namespace {
using namespace kernel;
using Clock = std::chrono::steady_clock;

void require(bool value) {
    if (!value)
        std::abort();
}

// Only the physical frame provider is synthetic. Pre-touch the host pages
// once. Keep zeroing, payload construction and publication inside the sample.
struct alignas(page_size) Page {
    std::byte data[page_size]{};
};

std::vector<Page> pages;
std::vector<u64> available;
unsigned budget = ~0u;

usize outstanding() {
    return pages.size() - available.size();
}

void prepare(unsigned peak) {
    // A payload page per task, with extra room for directory and radix pages.
    pages.resize(peak + peak / 16 + 8);
    available.reserve(pages.size());
    for (auto &page : pages)
        available.push_back(reinterpret_cast<u64>(&page) - boot::direct_base);
}

void check_returns() {
    require(!outstanding());
    std::sort(available.begin(), available.end());
    for (usize i = 0; i < pages.size(); ++i)
        require(vm::direct<Page>(available[i]) == &pages[i]);
}
} // namespace

namespace kernel {
[[noreturn]] void panic(const char *reason) {
    std::fprintf(stderr, "%s\n", reason);
    std::abort();
}

namespace vm {
[[gnu::noinline]] u64 metadata_frame() {
    if (!budget || available.empty())
        return 0;
    if (budget != ~0u)
        --budget;
    auto pa = available.back();
    available.pop_back();
    __builtin_memset(direct(pa), 0, page_size);
    return pa;
}

void release_metadata(u64 pa) {
    require(outstanding() && pa);
    available.push_back(pa);
}

void Space::destroy() {
    require(!root());
}

void PageTable::destroy() {
    panic("unexpected page table");
}

void release(u64) {
    panic("unexpected data page");
}
} // namespace vm
} // namespace kernel

namespace {
// One ordered writer. A real lookup also needs the caller's admission
// guarantees. Only directory and object work is represented here.
template <class T> class Tasks {
    static constexpr bool thread = std::same_as<T, Thread>;
    using Cell = std::conditional_t<thread, ThreadCell, ProcessGate>;
    TaskStorage<T, Cell> storage_;
    ProcessGate owner_{};

  public:
    static constexpr auto name = thread ? "thread" : "process";

    auto *lookup(u64 id) const { return storage_.lookup(TaskId{id}.index()); }

    T *find(u64 id) const {
        auto *cell = lookup(id);
        if (!cell)
            return nullptr;
        if constexpr (thread) {
            if (cell->owner.get() != &owner_)
                return nullptr;
        } else if (!cell->object || cell->object->life == Life::constructing)
            return nullptr;
        auto *object = cell->object;
        return object->id == id ? object : nullptr;
    }

    u64 create() {
        const auto result = storage_.create();
        require(bool(result));
        auto *task = *result;
        auto *cell = &storage_.publish(*task);
        if constexpr (thread)
            cell->owner.set(&owner_);
        else {
            task->gate = cell;
            task->life = Life::running;
        }
        return task->id;
    }

    void retire(u64 id) {
        auto *task = find(id);
        require(task);
        if constexpr (thread)
            lookup(id)->owner.set(nullptr);
        storage_.withdraw(*task);
        storage_.release(*task);
    }

    void rollback() {
        // Deny the payload, then the first directory frame. Neither
        // failure may claim a slot or leak the provisional payload.
        for (unsigned n = 0; n != 2; ++n) {
            budget = n;
            require(storage_.create() == std::unexpected(Status::no_memory));
            require(!outstanding() && !storage_.lookup(0));
        }
        budget = ~0u;
        const auto id = create();
        require(find(id) && !find(0));
        retire(id);
        const auto next = create();
        require(id != next && !find(id) && find(next));
        retire(next);
    }
};

struct Population {
    unsigned live, peak;
};

template <class T> void trial(Population size, unsigned round, bool validation) {
    const auto [live, peak] = size;
    Tasks<T> tasks;
    std::vector<u64> ids(peak);
    auto report = [&](const char *operation, unsigned count, double median, double tail,
                      u64 checksum) {
        std::printf("%s,%u,%u,%u,%zu,%zu,%s,%u,%.3f,%.3f,%llu\n", tasks.name, live, peak, round,
                    sizeof(T), outstanding() - live, operation, count, median, tail,
                    static_cast<unsigned long long>(checksum));
    };

    auto elapsed = [](Clock::time_point start, unsigned n) {
        return std::chrono::duration<double, std::nano>(Clock::now() - start).count() / n;
    };

    auto begin = Clock::now();
    for (auto &id : ids)
        id = tasks.create();
    const auto fill = elapsed(begin, peak);
    const auto retained = outstanding() - peak;
    if (validation)
        std::shuffle(ids.begin(), ids.end(), std::mt19937(0x3184 + round));
    begin = Clock::now();
    for (unsigned i = live; i < peak; ++i)
        tasks.retire(ids[i]);
    const auto shrink = live == peak ? 0.0 : elapsed(begin, peak - live);
    require(retained && outstanding() == retained + live);
    for (unsigned i = 0; i < peak; ++i)
        require(bool(tasks.find(ids[i])) == (i < live));
    report("grow", peak, fill, 0, ids[0]);
    if (live < peak)
        report("shrink", peak - live, shrink, 0, ids[live]);

    constexpr unsigned warm = 8, samples_count = 257, batch = 128;
    std::mt19937 random(0xa371 + round);
    std::vector<unsigned> lanes((warm + samples_count) * batch);
    for (auto &lane : lanes) {
        const u64 pick = random() % live;
        lane = validation ? pick * pick / live : pick;
    }
    auto measure = [&](const char *name, auto operation) {
        std::array<double, samples_count> samples{};
        unsigned cursor = 0;
        u64 checksum = 0;
        auto sample = [&] {
            const auto start = Clock::now();
            for (unsigned i = 0; i < batch; ++i) {
                const auto slot = cursor++;
                checksum += operation(ids[lanes[slot]], slot);
            }
            asm volatile("" ::: "memory");
            return elapsed(start, batch);
        };
        for (unsigned i = 0; i < warm; ++i)
            sample();
        for (auto &value : samples)
            value = sample();
        std::sort(samples.begin(), samples.end());
        require(outstanding() == retained + live);
        report(name, batch, samples[samples.size() / 2], samples[samples.size() * 99 / 100],
               checksum);
    };

    auto replace = [&](u64 &id, unsigned) {
        tasks.retire(id);
        id = tasks.create();
        return id;
    };
    if (validation) {
        measure("mixed", [&](u64 &id, unsigned position) -> u64 {
            if (position % 7 == 0)
                return replace(id, position);
            if (position % 5 == 0) {
                require(!tasks.find(id ^ (1ull << 32)));
                return 1;
            }
            return tasks.find(id)->id;
        });
    } else {
        measure("lookup", [&](u64 id, unsigned) { return tasks.lookup(id)->name.value; });
        measure("resolve", [&](u64 id, unsigned) { return tasks.find(id)->id; });
        measure("replace", replace);
    }
    for (unsigned i = 0; i < live; ++i)
        tasks.retire(ids[i]);
    require(outstanding() == retained);
}
} // namespace

int main(int argc, char **argv) {
    const std::string_view mode = argc > 1 ? argv[1] : "--check";
    const bool validation = mode == "--validation";
    if (argc > 2 || (!validation && mode != "--measure" && mode != "--check"))
        return 1;
    std::vector<Population> cases{{24, 24}, {24, 2048}, {24, 65664}, {65664, 65664}};
    if (validation)
        cases = {{37, 37}, {37, 65539}, {4099, 65539}};
    if (mode == "--check")
        cases = {{17, 257}};
    prepare(cases.back().peak);
    Tasks<Process>().rollback();
    Tasks<Thread>().rollback();
    check_returns();
    std::puts("kind,live,peak,round,object_bytes,directory_pages,operation,batch,ns_per_op,p99_"
              "batch_ns_per_op,checksum");
    const unsigned rounds = mode == "--check" ? 1 : 8;
    for (unsigned round = 0; round < rounds; ++round) {
        std::rotate(cases.begin(), cases.begin() + 1, cases.end());
        for (const auto size : cases) {
            trial<Process>(size, round, validation);
            check_returns();
            trial<Thread>(size, round, validation);
            check_returns();
        }
    }
}
