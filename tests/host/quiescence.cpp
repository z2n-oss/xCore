#include "task/owners.hpp"
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <thread>

namespace {
constexpr unsigned cpus = 8;
using kernel::Owners;
using Domain = kernel::Admission<cpus>;
constexpr auto all = Owners::all();
constexpr auto source = Owners::slot(0), target = Owners::slot(31), independent = Owners::slot(3);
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
    std::optional<Participant> active[cpus];
    for (unsigned first = 0; first < cpus; ++first) {
        for (unsigned cpu = 0; cpu < cpus; ++cpu)
            require(bool(active[cpu].emplace(domain, cpu, all)), "missing admission");
        require(!domain.try_close(all), "coordinator admitted over a participant");
        unsigned left = 0;
        unsigned observed = 0;
        domain.close(all, Owners{}, [&](bool initial) {
            observed += initial;
            require(left < cpus, "wait after final exit");
            const auto cpu = (first + left++) % cpus;
            active[cpu].reset();
            require(!Participant(domain, cpu, all), "admission during drain");
        });
        require(left == cpus, "premature closure");
        // The scan starts at zero. Slots retired while waiting for
        // slot zero are already empty when the scan reaches them.
        require(observed == (first ? first : cpus), "counted unobserved or repeated slots");
        domain.open();
        require(domain.try_close(all), "try_close failed without participants");
        require(!Participant(domain, first, all), "admission after try_close");
        domain.open();
        domain.close(all, Owners{}, [](bool) { std::abort(); });
        domain.open();
    }
}

void scoped() {
    Domain domain;
    std::optional<Participant> reader, peer;
    require(bool(reader.emplace(domain, 0, source)), "source admission");
    require(reader->extend(independent) && reader->contains(source | independent),
            "extension dropped an owner");
    require(!domain.try_close(independent), "extension missing from row");
    require(bool(Participant(domain, 1, independent)), "failed try did not reopen");
    require(domain.try_close(Owners{}), "registry ticket drained a participant");
    require(bool(peer.emplace(domain, 1, target)), "registry ticket blocked a participant");
    domain.close(target, Owners{}, [&](bool first) {
        require(first && peer, "waited for a disjoint reader");
        require(!reader->extend(target) && !reader->contains(target) &&
                    reader->contains(source | independent),
                "refusal lost prior owners");
        peer.reset();
    });
    require(!peer && !Participant(domain, 1, target), "target escaped closure");
    Participant unrelated(domain, 2, independent);
    require(bool(unrelated), "disjoint admission refused");
    domain.close(target | source, target, [&](bool first) {
        require(first && reader, "waited beyond the newly covered set");
        reader.reset();
    });
    require(!reader, "refusal unpublished the source");
    require(!unrelated.extend(source) && !unrelated.extend(target), "partial writer closure");
    domain.open();
    require(unrelated.extend(source | target), "reopening lost");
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
        domain.close(independent, Owners{}, [](bool) { std::abort(); });
        domain.close(independent | target, independent, [](bool) { std::this_thread::yield(); });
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
    concurrent();
    std::puts("Quiescence checks passed");
}
