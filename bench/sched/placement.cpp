// Host-only coherence controls for CPU placement. Do not infer a guest
// timing from these samples. The release comparison uses the real kernel.
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sched.h>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using Word = std::atomic<uint64_t>;

struct alignas(64) Line {
    Word fields[2]{};
};

int number(std::string_view value) {
    int cpu{};
    const auto end = value.data() + value.size();
    const auto [next, error] = std::from_chars(value.data(), end, cpu);
    if (error != std::errc{} || next != end || cpu < 0 || cpu >= CPU_SETSIZE)
        std::abort();
    return cpu;
}

void pin(int cpu) {
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(cpu, &mask);
    if (sched_setaffinity(0, sizeof(mask), &mask))
        std::abort();
}

uint64_t stamp() {
    uint32_t low, high;
    asm volatile("lfence; rdtsc; lfence" : "=a"(low), "=d"(high)::"memory");
    return (uint64_t{high} << 32) | low;
}

void wait(const Word &word, uint64_t value) {
    while (word.load(std::memory_order_acquire) != value)
        __builtin_ia32_pause();
}

// Same handshakes and stores on both runs. Only the sampled line changes.
// Preallocate and touch the output before either CPU starts.
void read_cost(int peer, bool written) {
    Line ready, done, sample, other;
    std::vector<uint64_t> elapsed(32768);
    auto &source = (written ? sample : other).fields[0];
    std::jthread writer([&] {
        pin(peer);
        for (uint64_t i = 1; i <= elapsed.size(); ++i) {
            source.store(i, std::memory_order_relaxed);
            ready.fields[0].store(i, std::memory_order_release);
            wait(done.fields[0], i);
        }
    });
    for (uint64_t i = 1; i <= elapsed.size(); ++i) {
        wait(ready.fields[0], i);
        const auto begin = stamp();
        const auto value = sample.fields[0].load(std::memory_order_relaxed);
        elapsed[i - 1] = stamp() - begin;
        if (value != (written ? i : 0))
            std::abort();
        done.fields[0].store(i, std::memory_order_release);
    }
    writer.join();
    std::ranges::sort(elapsed);
    const auto rank = [&](size_t permille) {
        return static_cast<unsigned long long>(
            elapsed[(elapsed.size() * permille + 999) / 1000 - 1]);
    };
    std::printf("%d,%s,%zu,%llu,%llu,%llu,%llu,%llu\n", peer, written ? "peer" : "local",
                elapsed.size(), rank(500), rank(950), rank(990), rank(999), rank(1000));
}

enum class Update { separate, adjacent, bitmap };

void write_cost(int peer, Update layout, const char *name) {
    Line a, b;
    std::barrier barrier(2);
    constexpr unsigned pairs = 4096;
    std::array<uint64_t, 101> batches{};
    const auto update = [&](unsigned cpu, Word &field) {
        const auto bit = uint64_t{1} << cpu;
        for (unsigned i = 0; i < pairs; ++i) {
            if (layout == Update::bitmap) {
                field.fetch_or(bit, std::memory_order_relaxed);
                field.fetch_and(~bit, std::memory_order_relaxed);
            } else {
                field.exchange(bit, std::memory_order_relaxed);
                field.exchange(0, std::memory_order_relaxed);
            }
        }
    };
    std::jthread writer([&] {
        pin(peer);
        Word &word =
            layout == Update::separate ? b.fields[0] : a.fields[layout == Update::adjacent];
        for (size_t i = 0; i < batches.size(); ++i) {
            barrier.arrive_and_wait();
            update(1, word);
            barrier.arrive_and_wait();
        }
    });
    for (auto &ticks : batches) {
        barrier.arrive_and_wait();
        const auto begin = stamp();
        update(0, a.fields[0]);
        barrier.arrive_and_wait();
        ticks = (stamp() - begin) / pairs;
    }
    writer.join();
    if (a.fields[0] || a.fields[1] || b.fields[0])
        std::abort();
    std::ranges::sort(batches);
    std::printf("%d,%s,%zu,%llu,%llu,%llu,,%llu\n", peer, name, batches.size(),
                static_cast<unsigned long long>(batches[50]),
                static_cast<unsigned long long>(batches[95]),
                static_cast<unsigned long long>(batches[99]),
                static_cast<unsigned long long>(batches[100]));
}
} // namespace

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fputs("usage: placement-bench READER PEER ...\n", stderr);
        return 2;
    }
    const auto reader = number(argv[1]);
    pin(reader);
    std::puts("peer,mode,samples,p50,p95,p99,p999,max");
    for (int i = 2; i < argc; ++i) {
        const auto peer = number(argv[i]);
        if (reader == peer)
            return 2;
        read_cost(peer, false);
        read_cost(peer, true);
        write_cost(peer, Update::separate, "separate");
        write_cost(peer, Update::adjacent, "adjacent");
        write_cost(peer, Update::bitmap, "bitmap");
    }
}
