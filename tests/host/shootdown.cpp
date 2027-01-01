#include "../../kernel/vm/tlb.hpp"
#include "task/affinity.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <latch>
#include <thread>

namespace {
using kernel::vm::Shootdown;
using namespace xc;

constexpr u64 first = 0x0000'1234'567f'f000; // Last page before a 2 MiB boundary.
unsigned slabs{}, budget = ~0u;

void require(bool condition, const char *why) {
    if (!condition) {
        std::fprintf(stderr, "TLB shootdown check failed: %s\n", why);
        std::abort();
    }
}

void deliver(Shootdown &batch, unsigned cpu, u64 address, unsigned pages, bool expected) {
    unsigned calls = 0;
    const auto handled = batch.service(cpu, [&](u64 base, unsigned count) {
        ++calls;
        require(base == address && count == pages, "wrong invalidation range");
    });
    require(handled == expected && calls == unsigned(expected), "wrong callback count");
}

void growth() {
    Shootdown batch;
    budget = 0;
    require(batch.prepare(64) && !slabs, "unexpected allocation for inline mask");
    batch.reset();
    require(!batch.prepare(65), "failed to charge the extension");
    budget = 1;
    require(!batch.prepare(65536) && !slabs, "partial growth leaked a slab");
    budget = ~0u;
    require(batch.prepare(255) && slabs == 1, "full xAPIC address domain");
    batch.reset();
    require(!slabs, "mask release");
}

void full_domain() {
    using kernel::Affinity;
    static_assert(cpu_id_count == 65536 && Affinity::count(cpu_id_count) == 1024);
    static_assert(Affinity::valid(cpu_id_count, 1023, 1ull << 63));
    static_assert(!Affinity::valid(cpu_id_count, 1024, 1));
    static_assert(!Affinity::valid(65, 1ull << 32, 1));
    static_assert(!Affinity::valid(65, 1, 2));

    for (const auto cpus : {1u, 64u, 65u, 256u, 257u, 384u, 512u, 513u, 65535u, cpu_id_count}) {
        Affinity a, b;
        require(a.prepare(cpus) && b.prepare(cpus), "affinity storage");
        require(a.only() == Affinity::none, "empty affinity selected a CPU");
        a.allow_all(cpus);
        require(a.only() == (cpus == 1 ? 0 : Affinity::none),
                "multi-bit affinity treated as singleton");
        unsigned checked = 0;
        require(a.first_if([&](unsigned cpu) {
            require(cpu == checked++ && a.contains(cpu), "affinity scan");
            return false;
        }) == Affinity::none &&
                    checked == cpus,
                "offline CPUs in full affinity");
        const auto high = cpus - 1;
        a.select(high / 64, 1ull << (high % 64));
        b.inherit(a);
        a.select(0, 1);
        require(b.first() == high && b.contains(high) && a.first() == 0, "mask alias");
        require(b.only() == high && a.only() == 0, "lost a singleton outside the first word");
        if (cpus > 64) {
            Affinity wide;
            const auto status = wide.stage(cpus, Affinity::count(cpus), [&](unsigned i, u64 &word) {
                word = a.word(i) | b.word(i);
                return true;
            });
            require(status == Status::ok && wide.only() == Affinity::none,
                    "a later nonempty word must disqualify the first bit");
            wide.inherit(b);
            require(wide.only() == high, "replacing a wide mask retained an old bit");
        }
    }

    for (unsigned available = 0; available < 3; ++available) {
        budget = available;
        Affinity set;
        require(!set.prepare(cpu_id_count) && !slabs, "failed affinity leaked frames");
    }
    budget = ~0u;
    {
        Affinity draft;
        require(draft.stage(cpu_id_count, 1024,
                            [](unsigned i, u64 &word) {
                                word = 1;
                                return i != 1023;
                            }) == Status::fault,
                "incomplete input accepted");
    }
    require(!slabs, "failed affinity copy leaked frames");

    Shootdown batch;
    require(!batch.prepare(cpu_id_count + 1) && batch.prepare(cpu_id_count), "CPU ID range");
    batch.enter(0);
    batch.enter(65535);
    const auto issue = batch.publish(0, first, 1, [](u64 targets, unsigned base) {
        require(base == 65472 && targets == (1ull << 63), "last CPU target lost");
        return 1;
    });
    require(issue.local && issue.targets == 1, "last CPU not targeted");
    deliver(batch, 65535, first, 1, true);
    require(!batch.finish([] { require(false, "missing high acknowledgement"); }),
            "spurious high departure");
    batch.leave(0);
    batch.leave(65535);
    batch.reset();
}

void ranges() {
    Shootdown batch;
    require(batch.prepare(9) && !batch.readers(), "nonempty initial set");
    constexpr unsigned cpus = 8, all = (1u << cpus) - 1;
    for (u32 mask = 0; mask <= all; ++mask) {
        for (unsigned cpu = 0; cpu < cpus; ++cpu)
            if (mask & (1u << cpu))
                batch.enter(cpu);
        for (usize n :
             {0ul, 1ul, 2ul, 3ul, 4ul, 5ul, 15ul, 16ul, page_size - 1, page_size, ~usize{}}) {
            const auto base = n % 2 ? first : 0;
            const auto pages = n < page_size ? unsigned(n) : 0;
            const auto issued = batch.publish(8, base, n, [&](u64 targets, unsigned offset) {
                require(offset == 0 && targets == mask, "lost or spurious targets");
                return 1;
            });
            require(!issued.local && issued.targets == unsigned(__builtin_popcount(mask)) &&
                        issued.ipis == unsigned(mask != 0),
                    "range accounting");
            for (unsigned cpu = 0; cpu < cpus; ++cpu) {
                deliver(batch, cpu, base, pages, mask & (1u << cpu));
                deliver(batch, cpu, base, pages, false);
            }
            require(!batch.finish([] { require(false, "unacknowledged targets"); }),
                    "false departure");
        }
        for (unsigned cpu = 0; cpu < cpus; ++cpu)
            if (mask & (1u << cpu))
                batch.leave(cpu);
    }
    batch.reset();
}

void late_interrupt() {
    Shootdown batch;
    require(batch.prepare(255), "multigroup setup");
    for (unsigned cpu : {0u, 63u, 64u, 254u})
        batch.enter(cpu);
    const auto issue = batch.publish(0, first, 1, [](u64 mask, unsigned offset) {
        require((offset == 0 && mask == (u64{1} << 63)) || (offset == 64 && mask == 1) ||
                    (offset == 192 && mask == (u64{1} << 62)),
                "invalid remote word");
        return 1;
    });
    require(issue.local && issue.targets == 3 && issue.ipis == 3, "local target charged twice");
    deliver(batch, 0, first, 1, false);
    batch.leave(63);
    deliver(batch, 254, first, 1, true);
    batch.leave(254);
    // CPU 64 holds a live translation. Acknowledging before the callback
    // returns would let the writer complete without reaching its wait.
    std::latch started(1), release(1);
    bool observed = false, waited = false;
    std::jthread handler([&] {
        require(batch.service(64,
                              [&](u64 base, unsigned count) {
                                  require(base == first && count == 1, "delayed invalidation");
                                  started.count_down();
                                  release.wait();
                                  observed = true;
                              }),
                "missed delayed target");
    });
    started.wait();
    const auto departed = batch.finish([&] {
        if (!waited) {
            waited = true;
            release.count_down();
        }
        std::this_thread::yield();
    });
    require(waited && observed && departed == 1, "acknowledgement order or departure count");
    handler.join();

    // A delayed interrupt after re-entry can service only the new request.
    batch.enter(63);
    deliver(batch, 63, first, 1, false);
    auto second = batch.publish(64, 0, ~usize{}, [](u64 mask, unsigned base) {
        require(!base && mask == (u64{1} << 63 | 1), "bad low target group");
        return 2;
    });
    require(second.local && second.targets == 2 && second.ipis == 2, "unicast accounting");
    deliver(batch, 63, 0, 0, true);
    deliver(batch, 63, 0, 0, false);
    deliver(batch, 0, 0, 0, true);
    require(!batch.finish([] { require(false, "late IPI consumed a new generation"); }),
            "spurious departure after re-entry");
    batch.leave(64);
    require(batch.evict([&](u64 mask, unsigned base) {
        for (; mask; mask &= mask - 1)
            batch.leave(base + __builtin_ctzll(mask));
    }) == 2 && !batch.readers(),
            "eviction notification");
    batch.reset();
}

// Repeated masks and data exercise publication and acknowledgement
// without a barrier between the writer and these simulated processors.
void concurrent() {
    constexpr unsigned ids[]{0, 63, 64, 127, 128, 192, 254, 512};
    constexpr unsigned cpus = std::size(ids), all = (1u << cpus) - 1;
    constexpr unsigned rounds = 4 * (all + 1);
    const auto targets = [](unsigned round) { return round & 2u ? all : round / 4; };
    const auto stamp = [](unsigned round, unsigned cpu) { return (u64(round + 1) << 32) | cpu; };
    const auto address = [](unsigned round) { return first + (round / 2 % 8) * page_size; };
    Shootdown batch;
    require(batch.prepare(513), "multiple segment setup");
    u64 words[cpus]{};
    std::array<std::jthread, cpus> workers;
    for (unsigned i = 0; i < cpus; ++i) {
        workers[i] = std::jthread([&, i] {
            for (unsigned round = 0; round < rounds; ++round) {
                if (!(targets(round) & (1u << i)))
                    continue;
                const auto invalidate = [&](u64 base, unsigned count) {
                    require(base == address(round) && count == round / 2 % 5, "torn request");
                    require(words[i] == stamp(round, i), "stale publication");
                    words[i] = ~words[i];
                };
                while (!batch.service(ids[i], invalidate))
                    std::this_thread::yield();
            }
        });
    }
    for (unsigned round = 0; round < rounds; ++round) {
        const auto mask = targets(round);
        for (unsigned i = 0; i < cpus; ++i) {
            words[i] = stamp(round, i);
            if (mask & (1u << i))
                batch.enter(ids[i]);
        }
        const auto sent =
            batch.publish(3, address(round), round / 2 % 5, [](u64, unsigned) { return 1; });
        require(sent.targets == unsigned(__builtin_popcount(mask)), "target count");
        require(!batch.finish([] { std::this_thread::yield(); }), "wrong departure count");
        for (unsigned i = 0; i < cpus; ++i) {
            const auto value = stamp(round, i);
            require(words[i] == ((mask & (1u << i)) ? ~value : value), "stale receipt");
            if (mask & (1u << i))
                batch.leave(ids[i]);
        }
    }
}
} // namespace

namespace kernel {
unsigned arch::cpu() {
    return 0;
}

[[noreturn]] void panic(const char *why) {
    require(false, why);
    std::abort();
}

namespace vm {
u64 allocate() {
    if (!budget)
        return 0;
    --budget;
    void *page = std::aligned_alloc(page_size, page_size);
    require(page, "host allocation");
    ++slabs;
    std::memset(page, 0, page_size);
    return reinterpret_cast<u64>(page) - boot::direct_base;
}

void release(u64 pa) {
    require(slabs, "duplicate release");
    --slabs;
    std::free(direct(pa));
}
} // namespace vm
} // namespace kernel

int main() {
    Shootdown::initialize(513);
    kernel::Affinity::initialize(513);
    growth();
    full_domain();
    ranges();
    late_interrupt();
    concurrent();
    require(!slabs, "shootdown storage leak");
    std::puts("TLB shootdown checks passed");
}
