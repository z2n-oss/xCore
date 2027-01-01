#include "bench/affinity.hpp"
#include "bench/array.hpp"
#include "client/console.hpp"
#include "bench/measure.hpp"
#include "bench/vm/page.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;
constexpr u32 rounds = 16;
constexpr u32 wave = 4;
constexpr u64 watchdog_ms = 10000;

struct Team {
    struct alignas(64) Progress {
        u32 step{};
        u32 round{};
        const char *failure{};
    };

    u32 count;
    benchmark::Array<Progress> peers{count};
    u32 failed{};

    u32 failure() const { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }
};

struct Lane {
    Team *team{};
    u32 id{}, round{}, step{};

    bool fail(const char *reason) const {
        auto &mine = team->peers[id];
        mine.round = round;
        mine.failure = reason;
        u32 clear = 0;
        __atomic_compare_exchange_n(&team->failed, &clear, id + 1, false, __ATOMIC_RELEASE,
                                    __ATOMIC_RELAXED);
        return false;
    }

    bool meet() {
        // A blocking wait could discard the translation under test. Each
        // pinned participant publishes its own increasing phase in user mode.
        __atomic_store_n(&team->peers[id].step, ++step, __ATOMIC_RELEASE);
        u64 deadline = 0;
        for (u32 i = 0; i < team->count; ++i) {
            unsigned spins = 0;
            while (__atomic_load_n(&team->peers[i].step, __ATOMIC_ACQUIRE) < step) {
                if (team->failure())
                    return false;
                asm volatile("pause" ::: "memory");
                if (++spins % 32768 == 0) {
                    if (!deadline)
                        deadline = clock_ms() + watchdog_ms;
                    else if (clock_ms() >= deadline)
                        return fail("barrier");
                }
            }
        }
        return !team->failure();
    }
};

template <class Task> bool together(u32 count, Task task) {
    Team team{count};

    struct Participant {
        Lane lane;
        Task *work;
    };

    benchmark::Array<Participant> participants(count);
    benchmark::Array<Thread> helpers(count);
    if (!team.peers || !participants || !helpers) {
        line("VMPARALLEL FAIL stage=workers");
        return false;
    }
    auto enter = [](void *argument) -> i32 {
        auto &p = *static_cast<Participant *>(argument);
        auto &lane = p.lane;
        if (!benchmark::pinned(lane.id)) {
            lane.fail("affinity");
            return 1;
        }
        return lane.meet() && (*p.work)(lane) ? 0 : 1;
    };
    participants[0] = {{&team, 0}, &task};
    auto &main = participants[0].lane;
    for (u32 i = 1; i < count; ++i) {
        participants[i] = {{&team, i}, &task};
        if (helpers[i].start_on(enter, &participants[i], i) != Status::ok) {
            main.fail("start");
            break;
        }
    }
    if (!team.failure())
        enter(&participants[0]);
    for (u32 i = 1; i < count && helpers[i].id(); ++i) {
        auto joined = helpers[i].join();
        if ((!joined || *joined) && !team.failure())
            main.fail("join");
    }
    if (const auto failed = team.failure()) {
        auto &peer = team.peers[failed - 1];
        Text<112> error;
        line(error.append("VMPARALLEL FAIL stage=")
                 .append(peer.failure)
                 .append(" cpu=")
                 .decimal(failed - 1)
                 .append(" round=")
                 .decimal(peer.round)
                 .c_str());
        return false;
    }
    return true;
}

// Each CPU launches a short-lived thread. The thread ID identifies
// its stack, mapping and join slot.
bool churn(u32 id) {
    Thread thread;
    auto job = [](void *) -> i32 {
        auto page = Mapping::allocate(1);
        if (!page || *page->data<volatile u32>())
            return 0;
        const auto tid = thread_id();
        *page->data<volatile u64>() = tid;
        auto copy = page->snapshot();
        if (!copy)
            return 0;
        *copy->data<volatile u64>() = ~tid;
        return *page->data<volatile u64>() == tid && *copy->data<volatile u64>() == ~tid ? i32(tid)
                                                                                         : 0;
    };
    if (thread.start_on(job, nullptr, id) != Status::ok)
        return false;
    const auto tid = thread.id();
    auto result = thread.join();
    return result && u32(*result) == u32(tid);
}

u64 tag(u32 round, u32 id, u32 phase) {
    return 0xface000000000000ull | (u64(round) << 32) | (u64(id) << 16) | phase;
}

bool exercise(u32 cpus) {
    const auto stride = benchmark::page_stride(cpus);
    auto page = Mapping::allocate(1);
    auto object = create_memory(2);
    if (!page || !object) {
        line("VMPARALLEL FAIL stage=allocate");
        return false;
    }
    auto anchors = Mapping::map(object->get(), true);
    auto view = Mapping::create({.length = page_size, .memory = object->get()});
    if (!anchors || !view) {
        line("VMPARALLEL FAIL stage=map");
        return false;
    }
    const auto address = view->address();
    auto *source = page->data<volatile u64>();
    auto *frames = anchors->data<volatile u64>();
    Mapping frozen;
    return together(cpus, [&](Lane &lane) {
        const auto id = lane.id;
        const auto slot = id * stride;
        for (auto &r = lane.round; r < rounds; ++r) {
            const auto owner = r % cpus;
            const auto writer = (owner + 1) % cpus;
            // Each core starts with a writable translation. No other core
            // reads its tag until every store has been published.
            source[slot] = tag(r, id, 1);
            if (!lane.meet())
                return false;
            if (id == owner) {
                auto copy = page->snapshot();
                if (!copy)
                    return lane.fail("snapshot");
                frozen = std::move(*copy);
            }
            if (!lane.meet())
                return false;
            auto *old = frozen.data<volatile u64>();
            if (source[slot] != tag(r, id, 1) || old[slot] != tag(r, id, 1))
                return lane.fail("before-cow");
            if (!lane.meet())
                return false;
            if (id == writer)
                source[slot] = tag(r, id, 2);
            if (!lane.meet())
                return false;
            for (u32 i = 0; i < cpus; ++i)
                if (source[i * stride] != tag(r, i, i == writer ? 2 : 1) ||
                    old[i * stride] != tag(r, i, 1))
                    return lane.fail("cow");
            if (!lane.meet())
                return false;
            if (id == owner && frozen.unmap() != Status::ok)
                return lane.fail("release");
            if (!lane.meet())
                return false;

            // Both backing frames stay live, so frame recycling cannot
            // disguise a stale translation after the fixed-address remap.
            const usize next = (r + 1) % 2;
            auto *before = frames + (1 - next) * (page_size / sizeof(u64));
            auto *after = frames + next * (page_size / sizeof(u64));
            after[slot] = tag(r, id, 4);
            view->data<volatile u64>()[slot] = tag(r, id, 3);
            if (!lane.meet())
                return false;
            if (id == owner) {
                if (view->unmap() != Status::ok)
                    return lane.fail("unmap");
                auto replacement = Mapping::create({.length = page_size,
                                                    .address = address,
                                                    .offset = next * page_size,
                                                    .memory = object->get()});
                if (!replacement || replacement->address() != address ||
                    replacement->data<volatile u64>()[slot] != tag(r, id, 4))
                    return lane.fail("remap");
                *view = std::move(*replacement);
            }
            if (!lane.meet())
                return false;
            auto *current = view->data<volatile u64>();
            if (current[slot] != tag(r, id, 4))
                return lane.fail("stale-read");
            current[slot] = tag(r, id, 5);
            if (!lane.meet())
                return false;
            for (u32 i = 0; i < cpus; ++i)
                if (before[i * stride] != tag(r, i, 3) || after[i * stride] != tag(r, i, 5) ||
                    current[i * stride] != tag(r, i, 5))
                    return lane.fail("stale-write");
            if (!lane.meet())
                return false;
            if ((r + 1) % wave == 0) {
                if (!churn(id))
                    return lane.fail("churn");
                if (!lane.meet())
                    return false;
            }
        }
        return true;
    });
}

constexpr usize words = page_size / sizeof(u64);
constexpr u64 boundary = 512 * page_size;

bool revoke(u32 pages = 1, u32 cpus = 2) {
    auto object = create_memory(1);
    if (!object)
        return false;
    auto shared = Mapping::map(object->get(), true);
    if (!shared)
        return false;
    auto *marker = shared->data<u32>();
    __atomic_store_n(marker, 0, __ATOMIC_RELEASE);
    auto child = fork_process();
    if (!child)
        return false;
    if (!*child) {
        // A shared mapping can be lazy again in the child. Populate the
        // marker before warming the translation, so it cannot fault later
        // between the downgrade and the forbidden store.
        __atomic_store_n(marker, 0, __ATOMIC_RELEASE);
        auto page = pages == 1 ? Mapping::allocate(1)
                               : Mapping::create({.length = pages * page_size,
                                                  .alignment = boundary,
                                                  .phase = boundary - page_size});
        if (page)
            together(cpus, [&](Lane &lane) {
                const bool writer = lane.id == cpus - 1;
                auto *word = page->data<volatile u64>() + (pages - 1) * words;
                if (writer)
                    for (u32 i = 0; i < pages; ++i)
                        page->data<volatile u64>()[i * words] = 1;
                if (!lane.meet())
                    return false;
                if (!lane.id && (*word != 1 || page->protect(Access::read) != Status::ok))
                    return lane.fail("protect");
                if (!lane.meet())
                    return false;
                if (writer) {
                    // A fault during setup must never count as a pass.
                    __atomic_store_n(marker, 1, __ATOMIC_RELEASE);
                    asm volatile("movq $2, (%0)" : : "r"(word) : "memory");
                    __atomic_store_n(marker, 2, __ATOMIC_RELEASE);
                    return lane.fail("stale-permission");
                }
                return lane.meet();
            });
        exit_process(1);
    }
    auto result = wait_process(*child);
    return result && result->vector == 14 && result->code == -1 &&
           __atomic_load_n(marker, __ATOMIC_ACQUIRE) == 1;
}

namespace shoot {
constexpr u32 cow_rounds = 32, warmup = 16, samples = 256;
constexpr u32 lengths[] = {1,  2,  3,  4,  5,  7,  8,  9,   15,  16,
                           17, 31, 32, 33, 63, 64, 65, 511, 512, 513};
constexpr u32 ranges = sizeof(lengths) / sizeof(lengths[0]);

bool publish(u32 cpus) {
    const auto stride = benchmark::page_stride(cpus);
    auto page = Mapping::allocate(1);
    if (!page)
        return false;
    auto *source = page->data<volatile u64>();
    Mapping frozen;

    struct alignas(64) Signal {
        u32 generation{};
    };

    benchmark::Array<Signal> written(cpus);
    if (!written)
        return false;
    return together(cpus, [&](Lane &lane) {
        const u32 id = lane.id;
        for (auto &r = lane.round; r < cow_rounds; ++r) {
            const auto first = (r / 2) % cpus;
            // Alternate all-writer rounds with one dedicated reader. On
            // two CPUs this also covers a lone writer with a remote reader.
            const auto reader = r % 2 ? (first + 1) % cpus : cpus;
            source[id * stride] = tag(r, id, 1);
            if (!lane.meet())
                return false;
            if (id == first) {
                auto snapshot = page->snapshot();
                if (!snapshot)
                    return lane.fail("snapshot");
                frozen = std::move(*snapshot);
            }
            if (!lane.meet())
                return false;
            // Retain the reader's old translation. Leave the other writers
            // free to walk the page table during the first writer's fault.
            if ((id == reader || id == first) && source[first * stride] != tag(r, first, 1))
                return lane.fail("prime");
            if (!lane.meet())
                return false;
            if (id != reader) {
                if (id != first)
                    for (u32 n = 0; n < (r % 8) * 8; ++n)
                        asm volatile("pause" ::: "memory");
                source[id * stride] = tag(r, id, 2);
                __atomic_store_n(&written[id].generation, r + 1, __ATOMIC_RELEASE);
            }
            // Inspect each store as soon as its independent signal arrives.
            // A barrier before this read could hide a stale translation.
            // A publication stays valid until the next barrier. Recheck
            // visible stores while other writers are still faulting.
            const auto deadline = clock_ms() + watchdog_ms;
            for (;;) {
                bool pending = false;
                for (u32 i = 0; i < cpus; ++i) {
                    if (i == reader)
                        continue;
                    if (__atomic_load_n(&written[i].generation, __ATOMIC_ACQUIRE) != r + 1)
                        pending = true;
                    else if (source[i * stride] != tag(r, i, 2))
                        return lane.fail("publication");
                }
                if (lane.team->failure())
                    return false;
                if (!pending)
                    break;
                if (clock_ms() >= deadline)
                    return lane.fail("writer-timeout");
            }
            if (id == reader && source[id * stride] != tag(r, id, 1))
                return lane.fail("reader");
            for (u32 i = 0; i < cpus; ++i)
                if (frozen.data<volatile u64>()[i * stride] != tag(r, i, 1))
                    return lane.fail("frozen");
            if (!lane.meet())
                return false;
            if (id == first && frozen.unmap() != Status::ok)
                return lane.fail("release");
            if (!lane.meet())
                return false;
        }
        return true;
    });
}

bool remap(u32 cpus) {
    const auto stride = benchmark::page_stride(cpus);
    constexpr auto largest = lengths[ranges - 1];
    constexpr auto sentinel = words - 1;
    static_assert(largest * page_size <= boundary + page_size);
    auto object = create_memory(2 * largest);
    if (!object)
        return false;
    auto anchors = Mapping::map(object->get(), true);
    auto gap =
        Mapping::create({.length = 2 * boundary, .alignment = boundary, .access = Access::none});
    if (!anchors || !gap || gap->address() % boundary)
        return false;
    // Hold two entire leaf-table spans through thread creation. The first
    // page is alone in its table. Larger views straddle the 2 MiB boundary.
    const auto address = gap->address() + boundary - page_size;
    auto *before = anchors->data<volatile u64>();
    auto *after = before + largest * words;
    Mapping view;
    auto install = [&](u32 pages, usize offset) {
        auto mapping = Mapping::create({.length = pages * page_size,
                                        .address = address,
                                        .offset = offset,
                                        .memory = object->get()});
        if (!mapping || mapping->address() != address)
            return false;
        view = std::move(*mapping);
        return true;
    };
    return together(cpus, [&](Lane &lane) {
        const auto slot = lane.id * stride;
        for (auto &r = lane.round; r < ranges; ++r) {
            const bool owner = lane.id == r % cpus;
            const auto count = lengths[r];
            if (owner) {
                if ((!r && gap->unmap() != Status::ok) || !install(count, 0))
                    return lane.fail("place");
                for (u32 i = 0; i < count; ++i) {
                    before[i * words + sentinel] = tag(r, i, 1);
                    after[i * words + sentinel] = tag(r, i, 2);
                    if (view.data<volatile u64>()[i * words + sentinel] != tag(r, i, 1))
                        return lane.fail("prime-old");
                }
            }
            if (!lane.meet())
                return false;
            for (u32 i = 0; i < count; ++i) {
                auto *page = view.data<volatile u64>() + i * words;
                if (page[sentinel] != tag(r, i, 1))
                    return lane.fail("old-frame");
                page[slot] = tag(r, i, 3);
            }
            if (!lane.meet())
                return false;
            if (owner) {
                if (view.unmap() != Status::ok || !install(count, largest * page_size))
                    return lane.fail("replace");
                // Install the new PTEs before peers resume. An unrelated
                // first-touch fault could flush their previous translations.
                for (u32 i = 0; i < count; ++i)
                    if (view.data<volatile u64>()[i * words + sentinel] != tag(r, i, 2))
                        return lane.fail("prime-new");
            }
            if (!lane.meet())
                return false;
            for (u32 i = 0; i < count; ++i) {
                auto *page = view.data<volatile u64>() + i * words;
                if (page[sentinel] != tag(r, i, 2))
                    return lane.fail("new-frame");
                page[slot] = tag(r, i, 4);
            }
            if (!lane.meet())
                return false;
            for (u32 i = 0; i < count; ++i)
                if (before[i * words + slot] != tag(r, i, 3) ||
                    after[i * words + slot] != tag(r, i, 4))
                    return lane.fail("aliases");
            if (!lane.meet())
                return false;
            if (owner && view.unmap() != Status::ok)
                return lane.fail("unmap");
            if (!lane.meet())
                return false;
        }
        return true;
    });
}

bool measure(u32 cpus, u64 *ticks) {
    const auto stride = benchmark::page_stride(cpus);
    auto page = Mapping::allocate(1);
    if (!page)
        return false;
    auto *data = page->data<volatile u64>();
    return together(cpus, [&](Lane &lane) {
        const auto id = lane.id;
        for (auto &r = lane.round; r < warmup + samples; ++r) {
            data[id * stride] = tag(r, id, 1);
            if (!lane.meet())
                return false;
            if (!id) {
                const auto start = benchmark::timestamp();
                const auto status = page->protect(Access::read);
                const auto end = benchmark::timestamp();
                if (status != Status::ok || end <= start)
                    return lane.fail("downgrade");
                if (r >= warmup)
                    ticks[r - warmup] = end - start;
            }
            if (!lane.meet())
                return false;
            const auto peer = (id + 1) % cpus;
            if (data[peer * stride] != tag(r, peer, 1))
                return lane.fail("readback");
            if (!lane.meet())
                return false;
            if (!id && page->protect(Access::read_write) != Status::ok)
                return lane.fail("restore");
            if (!lane.meet())
                return false;
        }
        return true;
    });
}

constexpr u32 sweep_samples = 128;

// Time a batch with a warm translation on each CPU. Read the resulting
// mapping on every core so the cost of refilling unrelated entries is
// visible in the round-trip time as well as the writer's own latency.
bool sweep_case(u32 cpus, u32 pages, bool freeze, u64 &total) {
    const auto stride = benchmark::page_stride(cpus);
    auto region = Mapping::allocate(pages);
    if (!region)
        return false;
    constexpr u32 words = page_size / sizeof(u64);
    auto *data = region->data<volatile u64>();
    Mapping copy;
    u64 writer[sweep_samples]{}, readers[sweep_samples]{};
    if (!together(cpus, [&](Lane &lane) {
            const auto id = lane.id;
            const auto peer = (id + 1) % cpus;
            for (auto &r = lane.round; r < warmup + sweep_samples; ++r) {
                for (u32 i = 0; i < pages; ++i)
                    data[i * words + id * stride] = tag(r, id, i);
                if (!lane.meet())
                    return false;
                u64 begin = 0, done = 0;
                if (!id) {
                    begin = benchmark::timestamp();
                    if (freeze) {
                        auto result = region->snapshot();
                        if (!result)
                            return lane.fail("snapshot");
                        copy = std::move(*result);
                    } else if (region->protect(Access::read) != Status::ok) {
                        return lane.fail("downgrade");
                    }
                    done = benchmark::timestamp();
                }
                if (!lane.meet())
                    return false;
                const auto *check = freeze ? copy.data<volatile u64>() : data;
                for (u32 i = 0; i < pages; ++i)
                    if (check[i * words + peer * stride] != tag(r, peer, i) ||
                        data[i * words + peer * stride] != tag(r, peer, i))
                        return lane.fail("readback");
                if (!lane.meet())
                    return false;
                if (!id) {
                    const auto end = benchmark::timestamp();
                    if (end <= done || done <= begin)
                        return lane.fail("clock");
                    if (r >= warmup) {
                        writer[r - warmup] = done - begin;
                        readers[r - warmup] = end - begin;
                        total += end - begin;
                    }
                    if (freeze && copy.unmap() != Status::ok)
                        return lane.fail("release");
                    if (region->protect(Access::read_write) != Status::ok)
                        return lane.fail("restore");
                }
                if (!lane.meet())
                    return false;
            }
            return true;
        }))
        return false;
    auto a = benchmark::percentiles(writer, sweep_samples);
    auto b = benchmark::percentiles(readers, sweep_samples);
    Text<208> out;
    line(out.append(freeze ? "snapshot" : "protect")
             .decimal(pages)
             .append(" writer_p50=")
             .decimal(a.p50)
             .append(" writer_p95=")
             .decimal(a.p95)
             .append(" writer_p99=")
             .decimal(a.p99)
             .append(" readers_p50=")
             .decimal(b.p50)
             .append(" readers_p95=")
             .decimal(b.p95)
             .append(" readers_p99=")
             .decimal(b.p99)
             .c_str());
    return true;
}

int sweep(u32 cpus) {
    u64 total = 0;
    constexpr u32 sizes[] = {1, 2, 4, 8, 15, 16, 32, 64};
    for (auto n : sizes)
        if (!sweep_case(cpus, n, false, total))
            return 1;
    if (!sweep_case(cpus, 1, true, total) || !sweep_case(cpus, 32, true, total))
        return 1;
    Text<128> out;
    line(out.append("SWEEP PASS cpus=")
             .decimal(cpus)
             .append(" samples=")
             .decimal(sweep_samples)
             .append(" elapsed_tsc=")
             .decimal(total)
             .c_str());
    return 0;
}

// Keep all CPUs resident while a sparse view is replaced at the same
// address. Touch one leaf per table and verify a fresh frame on every
// reuse. The counter window excludes mapping, first faults and cleanup.
bool holes(u32 cpus) {
    constexpr auto extent = 2 * boundary;
    constexpr u32 span = boundary / page_size;
    const auto stride = benchmark::page_stride(cpus);
    Mapping view;
    u64 address = 0, ticks[sweep_samples]{}, elapsed = 0;
    u64 batches = 0, drains = 0, targets = 0, commands = 0, full = 0, departures = 0;
    if (!together(cpus, [&](Lane &lane) {
            const auto slot = lane.id * stride;
            for (auto &r = lane.round; r < warmup + sweep_samples; ++r) {
                if (!lane.id) {
                    auto area = Mapping::create(
                        {.length = extent, .address = address, .alignment = boundary});
                    if (!area || (address && area->address() != address))
                        return lane.fail("sparse mapping");
                    address = area->address();
                    view = std::move(*area);
                }
                if (!lane.meet())
                    return false;
                for (u32 i = 0; i < 2; ++i) {
                    auto *page = view.data<volatile u64>() + (i * span + r / 2 % span) * words;
                    if (page[slot])
                        return lane.fail("sparse reuse");
                    page[slot] = tag(r, lane.id, i);
                }
                if (!lane.meet())
                    return false;
                const auto next = (lane.id + 1) % cpus;
                for (u32 i = 0; i < 2; ++i) {
                    auto *page = view.data<volatile u64>() + (i * span + r / 2 % span) * words;
                    if (page[next * stride] != tag(r, next, i))
                        return lane.fail("sparse peer");
                }
                if (!lane.meet())
                    return false;
                if (!lane.id) {
                    const auto before = statistics();
                    const auto start = benchmark::timestamp();
                    const auto result = view.unmap();
                    const auto end = benchmark::timestamp();
                    const auto after = statistics();
                    if (result != Status::ok || end <= start)
                        return lane.fail("sparse unmap");
                    if (r >= warmup) {
                        ticks[r - warmup] = end - start;
                        elapsed += end - start;
                        const auto remote = after.tlb_targets - before.tlb_targets;
                        const auto left = after.tlb_departures - before.tlb_departures;
                        if (remote != after.tlb_acknowledged - before.tlb_acknowledged + left)
                            return lane.fail("unaccounted target");
                        batches += after.tlb_batches - before.tlb_batches;
                        drains += after.tlb_drains - before.tlb_drains;
                        targets += remote + after.tlb_drain_targets - before.tlb_drain_targets;
                        commands += after.tlb_ipis - before.tlb_ipis;
                        full += after.tlb_full - before.tlb_full;
                        departures += left;
                    }
                }
                if (!lane.meet())
                    return false;
            }
            return true;
        }))
        return false;
    const auto latency = benchmark::percentiles(ticks, sweep_samples);
    Text<320> out;
    out.append("HOLES PASS cpus=")
        .decimal(cpus)
        .append(" samples=")
        .decimal(sweep_samples)
        .append(" elapsed_tsc=")
        .decimal(elapsed)
        .append(" p50=")
        .decimal(latency.p50)
        .append(" p95=")
        .decimal(latency.p95)
        .append(" p99=")
        .decimal(latency.p99)
        .append(" batches=")
        .decimal(batches)
        .append(" drains=")
        .decimal(drains)
        .append(" targets=")
        .decimal(targets)
        .append(" ipis=")
        .decimal(commands)
        .append(" full=")
        .decimal(full)
        .append(" departures=")
        .decimal(departures);
    return !out.truncated() && print_bytes(out.c_str(), out.size(), true) == Status::ok;
}

struct Series {
    u64 ticks[sweep_samples]{};
    u64 batches{}, drains{};

    // Sample counters per call so dropping the previous view or reserving
    // an untouched range cannot contribute to the operation being timed.
    auto measure(u32 round, auto operation) {
        const auto before = statistics();
        const auto start = benchmark::timestamp();
        auto result = operation();
        const auto end = benchmark::timestamp();
        const auto after = statistics();
        if (round >= warmup && end > start && after.tlb_batches >= before.tlb_batches &&
            after.tlb_drains >= before.tlb_drains) {
            ticks[round - warmup] = end - start;
            batches += after.tlb_batches - before.tlb_batches;
            drains += after.tlb_drains - before.tlb_drains;
        }
        return result;
    }
};

bool unchanged(u32 cpus) {
    const auto stride = benchmark::page_stride(cpus);
    constexpr u32 pages = 128;
    auto page = Mapping::allocate(1);
    auto source = Mapping::allocate(1);
    if (!page || !source)
        return false;
    auto *read_only = page->data<volatile u64>();
    auto *original = source->data<volatile u64>();
    for (u32 id = 0; id < cpus; ++id) {
        read_only[id * stride] = tag(0, id, 1);
        original[id * stride] = tag(0, id, 2);
    }
    if (page->protect(Access::read) != Status::ok)
        return false;
    // Keep the initial view alive so the source stays shared, even
    // between releasing one measured snapshot and taking the next.
    auto anchor = source->snapshot();
    if (!anchor)
        return false;
    Mapping view;
    Series protect, snapshot, unmap;
    if (!together(cpus, [&](Lane &lane) {
            const auto id = lane.id;
            const auto slot = id * stride;
            for (auto &r = lane.round; r < warmup + sweep_samples; ++r) {
                if (read_only[slot] != tag(0, id, 1) || original[slot] != tag(0, id, 2))
                    return lane.fail("prime unchanged");
                if (!lane.meet())
                    return false;
                if (!id) {
                    if (protect.measure(r, [&] { return page->protect(Access::read); }) !=
                        Status::ok)
                        return lane.fail("repeat protect");
                    auto copy = snapshot.measure(r, [&] { return source->snapshot(); });
                    if (!copy)
                        return lane.fail("repeat snapshot");
                    view = std::move(*copy);
                }
                if (!lane.meet())
                    return false;
                if (cpu() != id || read_only[slot] != tag(0, id, 1) ||
                    original[slot] != tag(0, id, 2) ||
                    view.data<volatile u64>()[slot] != tag(0, id, 2) ||
                    anchor->data<volatile u64>()[slot] != tag(0, id, 2))
                    return lane.fail("unchanged readback");
                if (!lane.meet())
                    return false;
                if (!id) {
                    if (view.unmap() != Status::ok)
                        return lane.fail("release view");
                    auto empty = Mapping::allocate(pages);
                    if (!empty)
                        return lane.fail("reserve untouched");
                    const auto address = empty->address();
                    if (unmap.measure(r, [&] { return empty->unmap(); }) != Status::ok ||
                        protect_range(address, pages * page_size, Access::read) != Status::missing)
                        return lane.fail("untouched unmap");
                }
                if (!lane.meet())
                    return false;
            }
            return true;
        }))
        return false;

    original[0] = ~tag(0, 0, 2);
    if (anchor->data<volatile u64>()[0] != tag(0, 0, 2) ||
        detail::invoke(abi::Call::stats, page->address()) != i32(Status::fault))
        return false;

    u64 elapsed = 0;
    Text<512> out;
    out.append("UNCHANGED PASS cpus=").decimal(cpus).append(" samples=").decimal(sweep_samples);
    out.append(" pages=").decimal(pages);
    const auto append = [&](const char *name, Series &series) {
        for (auto time : series.ticks) {
            if (!time)
                return false;
            elapsed += time;
        }
        const auto rank = benchmark::percentiles(series.ticks, sweep_samples);
        const auto field = [&](const char *suffix, u64 value) {
            out.append(' ').append(name).append(suffix).decimal(value);
        };
        field("_p50=", rank.p50);
        field("_p95=", rank.p95);
        field("_p99=", rank.p99);
        field("_batches=", series.batches);
        field("_drains=", series.drains);
        return true;
    };
    if (!append("protect", protect) || !append("snapshot", snapshot) || !append("unmap", unmap))
        return false;
    out.append(" elapsed_tsc=").decimal(elapsed).append('\n');
    return !out.truncated() && print(out.c_str()) == Status::ok;
}

int run(u32 cpus) {
    u64 ticks[samples]{};
    if (!publish(cpus) || !remap(cpus) || !revoke(1, cpus) || !revoke(2, cpus) ||
        !revoke(lengths[ranges - 1], cpus) || !measure(cpus, ticks)) {
        line("SHOOT FAIL");
        return 1;
    }
    u64 elapsed = 0;
    for (auto ticks_per_call : ticks)
        elapsed += ticks_per_call;
    const auto latency = benchmark::percentiles(ticks, samples);
    Text<224> output;
    line(output.append("SHOOT PASS cpus=")
             .decimal(cpus)
             .append(" samples=")
             .decimal(samples)
             .append(" ranges=")
             .decimal(ranges)
             .append(" cow_rounds=")
             .decimal(cow_rounds)
             .append(" elapsed_tsc=")
             .decimal(elapsed)
             .append(" protect_p50=")
             .decimal(latency.p50)
             .append(" protect_p95=")
             .decimal(latency.p95)
             .append(" protect_p99=")
             .decimal(latency.p99)
             .c_str());
    return 0;
}
} // namespace shoot
} // namespace

int app_main(const abi::Startup &startup) {
    const auto cpus = cpu_count();
    const benchmark::Affinity mask;
    if (cpus < 2 || !benchmark::page_stride(cpus) || !mask || set_affinity(1) != Status::ok) {
        line("VMPARALLEL FAIL stage=setup");
        return 1;
    }
    ScopeExit restore{[&] { (void)mask.apply(); }};
    if (equal(startup.args, "holes")) {
        if (shoot::holes(cpus))
            return 0;
        line("HOLES FAIL");
        return 1;
    }
    if (equal(startup.args, "unchanged")) {
        if (shoot::unchanged(cpus))
            return 0;
        line("UNCHANGED FAIL");
        return 1;
    }
    if (equal(startup.args, "sweep"))
        return shoot::sweep(cpus);
    if (equal(startup.args, "shoot"))
        return shoot::run(cpus);
    if (!exercise(cpus))
        return 1;
    if (!revoke()) {
        line("VMPARALLEL FAIL stage=revocation");
        return 1;
    }
    Text<128> text;
    line(text.append("VMPARALLEL PASS cpus=")
             .decimal(cpus)
             .append(" rounds=")
             .decimal(rounds)
             .append(" threads=")
             .decimal(cpus * (rounds / wave))
             .append(" revoke=14")
             .c_str());
    return 0;
}
