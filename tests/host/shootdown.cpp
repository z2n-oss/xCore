#include "../../kernel/vm/tlb.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {
using kernel::vm::Shootdown;
using namespace xc;

constexpr unsigned cpus = Shootdown::max_cpus;
constexpr u32 all = (1u << cpus) - 1;
constexpr u64 first = 0x0000'1234'567f'f000; // Last page before a 2 MiB boundary.

void require(bool condition, const char *why) {
    if (!condition) {
        std::fprintf(stderr, "TLB shootdown check failed: %s\n", why);
        std::abort();
    }
}

void deliver(Shootdown &batch, unsigned cpu, u64 address, unsigned pages, bool expected) {
    const auto before = batch.pending();
    const auto bit = 1u << cpu;
    unsigned calls = 0;
    const auto handled = batch.service(cpu, [&](u64 base, unsigned count) {
        ++calls;
        require(base == address && count == pages, "wrong invalidation range");
        require(batch.pending() == before, "acknowledged before invalidation");
    });
    require(handled == expected && calls == unsigned(expected), "wrong callback count");
    require(batch.pending() == (before & ~bit), "wrong acknowledgement mask");
}

void ranges() {
    Shootdown batch;
    require(!batch.pending(), "nonempty initial request");
    for (u32 targets = 0; targets <= all; ++targets) {
        for (unsigned n = 0; n <= Shootdown::max_pages + 2; ++n) {
            const auto base = n % 2 ? first : 0;
            const auto pages = n <= Shootdown::max_pages ? n : 0;
            batch.publish(targets, base, n);
            require(batch.pending() == targets, "lost or spurious targets");
            for (u32 residents = 0; residents <= all; ++residents)
                require(batch.outstanding(residents) == bool(targets & residents), "resident mask");
            for (unsigned cpu = 0; cpu < cpus; ++cpu) {
                deliver(batch, cpu, base, pages, targets & (1u << cpu));
                deliver(batch, cpu, base, pages, false);
            }
            require(!batch.pending(), "unacknowledged targets");
            batch.clear();
        }
    }
}

void late_interrupt() {
    Shootdown batch;
    batch.publish(3, first, 1);
    // CPU 1 left the root before taking its interrupt. CPU 0 still owes an ack.
    require(batch.outstanding(1), "ignored a resident");
    deliver(batch, 0, first, 1, true);
    require(batch.pending() == 2 && !batch.outstanding(1), "waiting for a departed CPU");
    batch.clear();
    deliver(batch, 1, first, 1, false);

    // A delayed interrupt after re-entry can service only the new request.
    batch.publish(2, 0, ~usize{});
    deliver(batch, 1, 0, 0, true);
    deliver(batch, 1, 0, 0, false);
    batch.clear();
}

// Publish each request twice with identical bits but new data. The ordinary
// words below rely solely on publication and acknowledgement for ordering.
void concurrent() {
    constexpr unsigned rounds = 4 * (all + 1);
    const auto targets = [](unsigned round) { return round & 2u ? all : round / 4; };
    const auto stamp = [](unsigned round, unsigned cpu) { return (u64(round + 1) << 32) | cpu; };
    Shootdown batch;
    u64 words[cpus]{};
    std::array<std::jthread, cpus> workers;
    for (unsigned cpu = 0; cpu < cpus; ++cpu) {
        workers[cpu] = std::jthread([&, cpu] {
            for (unsigned round = 0; round < rounds; ++round) {
                if (!(targets(round) & (1u << cpu)))
                    continue;
                const auto invalidate = [&](u64 base, unsigned count) {
                    require(base == first && count == 3, "torn request");
                    require(words[cpu] == stamp(round, cpu), "stale publication");
                    words[cpu] = ~words[cpu];
                };
                while (!batch.service(cpu, invalidate))
                    std::this_thread::yield();
            }
        });
    }
    for (unsigned round = 0; round < rounds; ++round) {
        const auto mask = targets(round);
        for (unsigned cpu = 0; cpu < cpus; ++cpu)
            words[cpu] = stamp(round, cpu);
        batch.publish(mask, first, 3);
        while (batch.outstanding(all))
            std::this_thread::yield();
        for (unsigned cpu = 0; cpu < cpus; ++cpu) {
            const auto value = stamp(round, cpu);
            require(words[cpu] == ((mask & (1u << cpu)) ? ~value : value), "stale receipt");
        }
        batch.clear();
    }
}
} // namespace

int main() {
    ranges();
    late_interrupt();
    concurrent();
    std::puts("TLB shootdown checks passed");
}
