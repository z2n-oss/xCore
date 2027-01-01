#include "task/registry.hpp"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <latch>
#include <random>
#include <thread>
#include <vector>

namespace {
using namespace kernel;

void require(bool condition) {
    if (!condition)
        std::abort();
}

struct Frames {
    static inline usize outstanding{};
    static inline i32 budget{-1};

    static u64 allocate() {
        if (!budget)
            return 0;
        if (budget > 0)
            --budget;
        auto *p = std::aligned_alloc(page_size, page_size);
        require(p);
        __builtin_memset(p, 0, page_size);
        ++outstanding;
        return reinterpret_cast<u64>(p);
    }

    static u64 *data(u64 pa) { return reinterpret_cast<u64 *>(pa); }

    static void release(u64 pa) {
        require(outstanding != 0);
        --outstanding;
        std::free(data(pa));
    }

    struct Batch {
        void add(u64 pa) { release(pa); }
    };
};

struct Cell {
    TaskId name;
    u64 owner{};
    u64 object{};
};

using Directory = Registry<Cell, Frames>;

void boundary() {
    Directory directory;
    require(!directory.lookup(0) && !directory.lookup(~u32{}));
    Frames::budget = 0;
    require(directory.take() == std::unexpected(Status::no_memory) && !Frames::outstanding);
    std::vector<Cell *> cells;
    for (unsigned i = 0; i <= 65536; ++i) {
        if (i == 128 || i == 65536) {
            const auto before = Frames::outstanding;
            for (int budget = 0; budget < (i == 128 ? 2 : 3); ++budget) {
                Frames::budget = budget;
                require(directory.take() == std::unexpected(Status::no_memory));
                require(Frames::outstanding == before && !directory.lookup(i));
                require(directory.lookup(i - 1) == cells.back());
            }
        }
        Frames::budget = -1;
        auto item = directory.take();
        require(item && (*item)->name.value == TaskId{}.next(i));
        cells.push_back(*item);
    }
    for (unsigned i = 0; i < cells.size(); ++i)
        require(directory.lookup(i) == cells[i]);
    std::mt19937 rng(9701);
    std::shuffle(cells.begin(), cells.end(), rng);
    Frames::budget = 0;
    for (auto *item : cells) {
        item->object = item->name.value;
        require(directory.give(*item) && !directory.give(*item));
    }
    for (unsigned i = 0; i < cells.size(); ++i) {
        const auto result = directory.take();
        require(result.has_value());
        auto &cell = **result;
        require(cell.object && cell.name.value == cell.object + (1ull << 32));
        cell.object = 0;
    }
    auto &retired = *cells.back();
    retired.name.value |= 0x7fffffffull << 32;
    require(directory.give(retired));
    for (unsigned i = 0; i < 127; ++i) {
        auto cell = directory.take();
        require(cell && *cell != &retired);
    }
    require(directory.take() == std::unexpected(Status::no_memory));
}

void concurrent() {
    Directory directory;
    Frames::budget = -1;
    auto first = directory.take();
    require(first.has_value());
    (*first)->owner = 42;
    constexpr unsigned count = 131075;
    std::atomic<bool> done{};
    constexpr unsigned workers = 4;
    std::latch ready{workers};
    std::jthread readers[workers];
    for (auto &reader : readers)
        reader = std::jthread([&] {
            ready.count_down();
            for (unsigned cursor = 0; cursor < count;) {
                const auto finished = done.load(std::memory_order_acquire);
                const auto *cell = directory.lookup(cursor);
                if (cell) {
                    // The writer can still be assigning the identity in this cell.
                    require(cell->owner == (cursor ? 0u : 42u));
                    ++cursor;
                } else {
                    require(!finished);
                    std::this_thread::yield();
                }
                require(directory.lookup(0) == *first);
            }
        });
    ready.wait();
    for (unsigned i = 1; i < count; ++i)
        require(directory.take().has_value());
    done.store(true, std::memory_order_release);
}
} // namespace

int main() {
    boundary();
    require(!Frames::outstanding);
    concurrent();
    require(!Frames::outstanding);
    std::puts("registry growth, rollback, generation and publication passed");
}
