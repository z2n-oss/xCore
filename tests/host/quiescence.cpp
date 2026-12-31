#include "task/owners.hpp"
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <thread>

namespace kernel {
[[noreturn]] void panic(const char *) {
    std::abort();
}
} // namespace kernel

namespace {
constexpr unsigned cpus = 8;
using kernel::Owner;
using Domain = kernel::Admission;
kernel::ProcessGate gates[3];
constexpr Owner source{gates[0]}, target{gates[1]}, independent{gates[2]};
using Participant = Domain::Participant;
using xc::u64;

void require(bool condition, const char *why) {
    if (!condition) {
        std::fprintf(stderr, "quiescence check failed: %s\n", why);
        std::abort();
    }
}

void drain() {
    // Model all CPUs already inside. Retire one per wait callback so
    // this case exercises the slow path even on a single host CPU.
    Domain domain;
    domain.initialize(cpus);
    std::optional<Participant> active[cpus];
    for (unsigned first = 0; first < cpus; ++first) {
        for (unsigned cpu = 0; cpu < cpus; ++cpu)
            require(bool(active[cpu].emplace(domain, cpu, source)), "missing admission");
        unsigned left = 0;
        unsigned observed = 0;
        domain.mark(kernel::all_owners);
        domain.drain([&](bool initial) {
            observed += initial;
            require(left < cpus, "wait after final exit");
            const auto cpu = (first + left++) % cpus;
            active[cpu].reset();
            require(!Participant(domain, cpu, source), "admission during drain");
        });
        require(left == cpus, "premature closure");
        // The scan starts at zero. Slots retired while waiting for
        // slot zero are already empty when the scan reaches them.
        require(observed == (first ? first : cpus), "counted unobserved or repeated slots");
        domain.open();
        domain.mark(kernel::all_owners);
        domain.drain([](bool) { std::abort(); });
        require(!Participant(domain, first, source), "admission after closure");
        domain.open();
    }
}

void scoped() {
    Domain domain;
    domain.initialize(cpus);
    std::optional<Participant> reader, peer;
    require(bool(reader.emplace(domain, 0, source)), "source admission");
    require(reader->extend(independent) && reader->contains(source) &&
                reader->contains(independent),
            "extension dropped an owner");
    require(!domain.mark(Owner{}), "unexpected registry closure");
    require(bool(peer.emplace(domain, 1, target)), "registry ticket blocked a participant");
    domain.mark(target);
    domain.drain([&](bool first) {
        require(first && peer, "waited for a disjoint reader");
        require(!reader->extend(target) && !reader->contains(target) && reader->contains(source) &&
                    reader->contains(independent),
                "refusal lost prior owners");
        peer.reset();
    });
    require(!peer && !Participant(domain, 1, target), "target escaped closure");
    Participant unrelated(domain, 2, source);
    require(bool(unrelated), "disjoint admission refused");
    domain.mark(independent);
    domain.drain([&](bool first) {
        require(first && reader, "waited beyond the newly covered set");
        reader.reset();
    });
    require(!reader, "refusal unpublished the extension");
    require(!unrelated.extend(independent) && !unrelated.extend(target), "partial writer closure");
    domain.open();
    require(unrelated.extend(independent) && unrelated.extend(target), "reopening lost");
}

void large_scope() {
    Domain domain;
    domain.initialize(cpus);
    std::array<kernel::ProcessGate, 4097> objects{};
    const auto owner = [&](unsigned i) { return Owner{objects[i]}; };
    {
        Participant batch(domain, 0, {owner(0), owner(1)});
        require(batch && batch.size() == 2, "initial pair");
        for (unsigned i = 2; i <= xc::abi::depth; ++i)
            require(batch.extend(owner(i)), "incomplete short scope");
        require(batch.full() && !batch.extend(owner(2048)) && batch.extend(owner(1)),
                "overflow changed scope");
        for (unsigned i = 0; i <= xc::abi::depth; ++i)
            require(batch.contains(owner(i)), "lost prefix");
    }
    Participant disjoint(domain, 1, owner(1));
    std::optional<Participant> last;
    require(bool(last.emplace(domain, 0, owner(4096))), "last entry admission");
    for (unsigned i = 0; i < objects.size(); i += 2)
        require(domain.mark(owner(i)) && !domain.mark(owner(i)), "duplicate mark");
    domain.drain([&](bool first) {
        require(first && last && disjoint && !disjoint.extend(owner(4096)), "wrong drain");
        last.reset();
    });
    require(!last && disjoint.extend(owner(4095)), "disjoint extension");
    for (unsigned i = 0; i < objects.size(); ++i)
        require(bool(Participant(domain, 0, owner(i))) == bool(i % 2), "sparse exclusion");
    domain.open();
    for (unsigned i = 0; i < objects.size(); ++i)
        require(bool(Participant(domain, 0, owner(i))), "sparse reopening");
}

using Data = std::array<u64, 8>;

Data message(unsigned cpu, unsigned round, u64 count) {
    const auto tag = (u64(round) << 32) | cpu;
    return {tag, ~tag, count, ~count, tag + count, tag - count, tag ^ count, ~(tag ^ count)};
}

struct alignas(64) Lane {
    std::atomic<unsigned> started{}, denied{};
    u64 count{};
    Data data{};
};

void concurrent() {
    constexpr unsigned rounds = 512;
    Domain domain;
    domain.initialize(cpus);
    Lane lanes[cpus];
    std::atomic<unsigned> closed{};
    std::array<std::jthread, cpus> workers;
    for (unsigned cpu = 0; cpu < cpus; ++cpu) {
        lanes[cpu].data = message(cpu, 1, 0);
        workers[cpu] = std::jthread([&, cpu] {
            auto &lane = lanes[cpu];
            for (unsigned round = 1; round <= rounds; ++round) {
                unsigned attempts = 0;
                while (closed.load(std::memory_order_acquire) != round) {
                    if (++attempts % 16 == 0)
                        std::this_thread::yield();
                    // Half of the CPUs acquire target through an extension.
                    // The writer leaves source available throughout.
                    Participant work(domain, cpu, cpu % 2 ? source : target);
                    if (!work || !work.extend(target))
                        continue;
                    require(lane.data == message(cpu, round, lane.count), "stale reopening");
                    // Announce entry before modifying the ordinary data.
                    // Only leaving the domain publishes these writes.
                    if (!lane.count)
                        lane.started.store(round, std::memory_order_release);
                    lane.data = message(cpu, round, ++lane.count);
                }
                require(!Participant(domain, cpu, target), "admission while closed");
                {
                    Participant other(domain, cpu, source);
                    require(other && !other.extend(target) && other.contains(source),
                            "disjoint work during closure");
                }
                lane.denied.store(round, std::memory_order_release);
            }
        });
    }

    for (unsigned round = 1; round <= rounds; ++round) {
        for (auto &lane : lanes)
            while (lane.started.load(std::memory_order_acquire) != round)
                std::this_thread::yield();
        domain.mark(independent);
        domain.drain([](bool) { std::abort(); });
        domain.mark(target);
        domain.drain([](bool) { std::this_thread::yield(); });
        for (unsigned cpu = 0; cpu < cpus; ++cpu) {
            auto &lane = lanes[cpu];
            require(lane.count && lane.data == message(cpu, round, lane.count), "torn update");
        }
        closed.store(round, std::memory_order_release);
        for (auto &lane : lanes)
            while (lane.denied.load(std::memory_order_acquire) != round)
                std::this_thread::yield();
        // No test handshake publishes the next round's ordinary data.
        for (unsigned cpu = 0; cpu < cpus; ++cpu) {
            lanes[cpu].count = 0;
            lanes[cpu].data = message(cpu, round + 1, 0);
        }
        domain.open();
    }
}
} // namespace

int main() {
    drain();
    scoped();
    large_scope();
    concurrent();
    std::puts("Quiescence checks passed");
}
