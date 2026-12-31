#include "model.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <latch>
#include <thread>
#include <unistd.h>

namespace {
using namespace admission;
constexpr Targets low = slot(0), high = slot(31), unrelated = slot(14);

void require(bool valid, const char *message) {
    if (!valid) {
        std::fprintf(stderr, "admission check failed: %s\n", message);
        std::abort();
    }
}

// One producer. A blocked owner and a finished owner must be distinguishable
// without expecting the host scheduler to run either within a time window.
enum class Point { pending, queued, draining, entered };

struct Progress {
    std::atomic<Point> first{Point::pending};

    void report(Point value) {
        if (first.load(std::memory_order_relaxed) == Point::pending) {
            first.store(value, std::memory_order_release);
            first.notify_one();
        }
    }

    void stalled(Delay reason) {
        report(reason == Delay::ticket ? Point::queued : Point::draining);
        std::this_thread::yield();
    }

    Point wait() {
        first.wait(Point::pending, std::memory_order_relaxed);
        return first.load(std::memory_order_acquire);
    }
};

template <Layout layout> void isolation() {
    using D = Domain<layout>;
    D domain;
    std::latch active(1), release(1);
    std::jthread delayed([&] {
        typename D::Borrow borrow(domain, 0, low);
        require(borrow && borrow.extend(low), "self extension");
        active.count_down();
        release.wait();
    });
    active.wait();
    Progress main, other;
    const auto write = [&](Targets targets, Progress &progress) {
        typename D::Writer writer(domain, targets, [&](Delay d) { progress.stalled(d); });
        progress.report(Point::entered);
    };
    std::jthread primary([&] { write(high | low, main); });
    require(main.wait() == Point::draining, "missing borrower");
    require(!typename D::Borrow(domain, 1, high), "partially closed target set");
    constexpr bool global = layout == Layout::global;
    require(bool(typename D::Borrow(domain, 1, unrelated)) == !global, "unrelated read progress");
    std::jthread secondary([&] { write(unrelated, other); });
    require(other.wait() == (global ? Point::queued : Point::entered), "unrelated writer progress");
    release.count_down();
}

template <Layout layout> void publication_race() {
    using D = Domain<layout>;
    D domain;
    std::latch advertised(1);
    Progress target, source;
    const auto write = [&](Targets set, Progress &progress) {
        typename D::Writer writer(domain, set, [&](Delay d) { progress.stalled(d); });
        progress.report(Point::entered);
    };
    std::jthread peer([&] {
        advertised.wait();
        write(high, target);
    });
    std::jthread origin;
    {
        typename D::Borrow borrow(domain, 0, low);
        require(bool(borrow), "source admission");
        const auto extended = borrow.extend(high | unrelated, [&] {
            advertised.count_down();
            require(target.wait() == Point::draining, "missed expansion publication");
        });
        require(!extended && borrow, "accepted closed peer or released source");
        // The failed expansion has released the peer. Pause the source
        // until the peer has finished and the original gate starts to drain.
        peer.join();
        origin = std::jthread([&] { write(low, source); });
        require(source.wait() == Point::draining, "lost original protection");
    }
    origin.join();
    typename D::Writer verify(domain, ~Targets{});
}

template <Layout layout> void order() {
    using D = Domain<layout>;
    D domain;
    std::latch held(1), release(1);
    std::jthread owner([&] {
        typename D::Writer writer(domain, high);
        held.count_down();
        release.wait();
    });
    held.wait();
    Progress before, after;
    std::jthread pair([&] {
        typename D::Writer writer(
            domain, high | low, [&](Delay d) { (d == Delay::ticket ? before : after).stalled(d); });
        before.report(Point::entered);
        after.report(Point::entered);
    });
    require(before.wait() == Point::queued, "pair skipped ticket");
    typename D::Borrow first(domain, 0, low);
    if constexpr (layout == Layout::global) {
        require(!first, "global gate still open");
    } else {
        require(bool(first), "writer closed a gate before reserving all tickets");
        require(!first.extend(high), "extension through closed gate");
    }
    release.count_down();
    if constexpr (layout != Layout::global)
        require(after.wait() == Point::draining, "writer missed retained borrow");
}

template <Layout layout> void bounded() {
    using D = Domain<layout>;
    D domain;
    std::latch held(1), release(1);
    std::jthread owner([&] {
        typename D::Writer writer(domain, high);
        held.count_down();
        release.wait();
    });
    held.wait();
    Progress fallback, last;
    unsigned commits = 0;
    std::jthread reader([&] {
        const auto outcome = read(
            domain, 0, low, high, 8,
            [&](Access access) {
                require(access == Access::ordered, "unexpected reader progress");
                require(!commits++, "later writer overtook fallback");
                fallback.report(Point::entered);
            },
            [&](Delay d) { fallback.stalled(d); });
        constexpr unsigned expected = layout == Layout::global ? 8 : 0;
        require(outcome.fallback && outcome.denied == expected && outcome.rejected == 8 - expected,
                "incorrect aborts or retries");
    });
    require(fallback.wait() == Point::queued, "fallback missed ticket");
    std::jthread writer([&] {
        typename D::Writer guard(domain, high | low, [&](Delay d) { last.stalled(d); });
        require(commits++ == 1, "fallback made no progress");
        last.report(Point::entered);
    });
    require(last.wait() == Point::queued, "later writer entered early");
    release.count_down();
    reader.join();
    writer.join();
    require(commits == 2, "duplicate commit");
}

// An advertisement provides a discovery hint. Only compare the current
// generation after the target has actually been admitted.
template <Layout layout> void reuse() {
    using D = Domain<layout>;
    D domain;
    std::atomic<unsigned> published{1};
    unsigned payload = 1;
    const auto stale = published.load(std::memory_order_acquire);
    {
        typename D::Writer guard(domain, high);
        published.store(0, std::memory_order_release);
        published.store(++payload, std::memory_order_release);
    }
    typename D::Borrow reader(domain, 0, low);
    const auto resolve = [&](unsigned expected) -> const unsigned * {
        if (!reader.extend(high) || published.load(std::memory_order_acquire) != expected)
            return nullptr;
        return &payload;
    };
    require(!resolve(stale) && resolve(stale + 1) == &payload, "stale binding");
    require(reader.extend(~Targets{}), "32-slot expansion");
}

using Count = std::uint64_t;

struct Payload {
    struct Cell {
        Count value{}, stamp{};
    } cells[cpus]{};

    Count generation{}, inverse{~Count{}};

    void check(unsigned i) const {
        require(inverse == ~generation && cells[i].stamp == (generation ^ cells[i].value),
                "torn ordinary payload");
    }

    void update(unsigned i) {
        check(i);
        cells[i].stamp = generation ^ ++cells[i].value;
    }

    void advance() {
        for (unsigned i = 0; i < cpus; ++i)
            check(i);
        inverse = ~(++generation);
        for (auto &cell : cells)
            cell.stamp = generation ^ cell.value;
    }
};

template <Layout layout> void stress(unsigned rounds) {
    using D = Domain<layout>;
    D domain;
    Payload data[slots]{};
    Count expected[cpus][slots]{};
    std::latch start(cpus);
    std::array<std::jthread, cpus> workers;
    for (unsigned cpu = 0; cpu < cpus; ++cpu)
        workers[cpu] = std::jthread([&, cpu] {
            start.arrive_and_wait();
            for (unsigned n = 0; n < rounds; ++n) {
                const auto source = slot((n + cpu) % 4);
                const auto target = (n & 2) ? high : slot((n + cpu + 1) % 4);
                const auto both = source | target;
                const auto update = [&] {
                    each(both, [&](unsigned i) {
                        if (cpu < 2)
                            data[i].advance();
                        else
                            data[i].update(cpu);
                    });
                };
                if (cpu < 2) {
                    typename D::Writer writer(domain, both);
                    update();
                } else {
                    const auto outcome = read(domain, cpu, n & 1 ? source : both,
                                              n & 1 ? target : 0, 32, [&](Access) { update(); });
                    require((outcome.denied + outcome.rejected == 32) == outcome.fallback,
                            "retry budget");
                }
                each(both, [&](unsigned i) { ++expected[cpu][i]; });
            }
        });
    for (auto &worker : workers)
        worker.join();
    for (unsigned i = 0; i < slots; ++i) {
        require(data[i].generation == expected[0][i] + expected[1][i], "lost writer");
        for (unsigned cpu = 2; cpu < cpus; ++cpu) {
            data[i].check(cpu);
            require(data[i].cells[cpu].value == expected[cpu][i], "lost reader");
        }
    }
}

template <Layout layout> void check(unsigned rounds) {
    isolation<layout>();
    order<layout>();
    bounded<layout>();
    reuse<layout>();
    if constexpr (layout != Layout::global)
        publication_race<layout>();
    if (rounds)
        stress<layout>(rounds);
}
} // namespace

void admission::verify(unsigned rounds) {
    alarm(120);
    check<Layout::global>(rounds);
    check<Layout::mask>(rounds);
    check<Layout::rows>(rounds);
    std::printf("Admission checks passed, %u stress rounds per lane and layout\n", rounds);
}
