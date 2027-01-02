#include "../../kernel/vm/vm.hpp"
#include "../../kernel/index/frame_bands.hpp"
#include <barrier>
#include <bit>
#include <thread>
#include <mutex>
#include "../../kernel/log.hpp"
#include "../../kernel/arch/x86_64/platform.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <utility>

namespace {
using namespace kernel::vm;

// Production VM, range and page-tree code with a bounded host frame source.
// Translate these pages through the same direct-map arithmetic as the guest.
struct alignas(page_size) Page {
    u8 bytes[page_size];
};

constexpr unsigned frame_count = 640;
Page pages[frame_count]{};
u32 references[frame_count]{};
int budget = -1;
constexpr unsigned workers_per_test = 8, fixture_cpus = 257;
unsigned online = workers_per_test;
std::mutex frame_guard;
thread_local unsigned owner_cpu{};
thread_local Pool<Area>::Item *return_during_growth{};
bool simulate_remote, pending;
usize published_count;
u64 published_base;
unsigned batches, drains;
thread_local bool pressure;
thread_local unsigned watermark_reads;

void require(bool value, const char *why) {
    if (!value) {
        std::fprintf(stderr, "ownership check failed: %s\n", why);
        std::abort();
    }
}

u64 address(unsigned i) {
    return reinterpret_cast<u64>(&pages[i]) - boot::direct_base;
}

u32 &refs(u64 pa) {
    auto i = (pa - address(0)) / page_size;
    require(i && i < frame_count && address(i) == pa, "foreign frame");
    return references[i];
}

void reference_drops() {
    // Cross the old width without constructing billions of page aliases.
    auto many = std::bit_cast<FrameReferences>(u64{~u32{}});
    many.retain();
    require(!many.unique() && !many.drop(), "wide frame references");
    constexpr unsigned cpus = workers_per_test;
    FrameReferences count{};
    std::barrier phase(cpus);
    bool final[cpus]{};
    std::jthread workers[cpus];
    for (unsigned cpu = 0; cpu < cpus; ++cpu) {
        workers[cpu] = std::jthread([&, cpu] {
            for (unsigned round = 0; round < 1024; ++round) {
                if (!cpu) {
                    count.open();
                    require(count.unique(), "new frame");
                    for (unsigned i = 1; i < cpus; ++i)
                        count.retain();
                }
                phase.arrive_and_wait();
                // Keep one reference until this worker has returned all
                // its temporary COW views. Peers leave in varying orders.
                for (unsigned n = (round + cpu) % 8; n; --n) {
                    count.retain();
                    require(!count.unique() && !count.drop(), "early frame reclamation");
                }
                final[cpu] = count.drop();
                phase.arrive_and_wait();
                if (!cpu) {
                    unsigned winners = 0;
                    for (bool last : final)
                        winners += last;
                    require(winners == 1 && !count.unique(), "lost or repeated last reference");
                }
            }
        });
    }
}

// Two disjoint, unaligned RAM extents. The second has page numbers
// outside 32 bits. The test store has no entries for the intervening gap.
struct SparseMetadata {
    static constexpr unsigned extent = 64, width = kernel::index::FrameBand::width;
    static constexpr u64 high = u64{1} << 33;
    static inline kernel::index::FrameBand nodes[2][extent]{};

    static auto &band(u64 group) {
        const bool upper = group >= high / width;
        if (upper)
            group -= high / width;
        require(group < extent, "frame metadata touched a gap");
        return nodes[upper][group];
    }
};

void frame_bands() {
    constexpr auto high = SparseMetadata::high;
    constexpr unsigned workers = 5;
    constexpr unsigned frames = 4000;
    constexpr unsigned cpus = 3;
    kernel::index::FrameBands<SparseMetadata> map;
    map.initialize(cpus);
    map.seed(1, 13);
    map.seed(16, 2004);
    map.seed(high + 1, high + 2001);
    require(map.size() == frames && !map.under_pressure(1, frames - 1), "sparse frame seed");
    u64 held[workers][frames / workers];
    std::barrier phase(workers);
    std::jthread group[workers];
    for (unsigned cpu = 0; cpu < workers; ++cpu) {
        group[cpu] = std::jthread([&, cpu] {
            for (unsigned round = 0; round < 12; ++round) {
                for (auto &frame : held[cpu]) {
                    frame = map.take(round % 2 ? cpu % cpus : 0);
                    require((frame && frame < 13) || (frame >= 16 && frame < 2004) ||
                                (frame > high && frame <= high + 2000),
                            "frame allocation in a hole");
                }
                phase.arrive_and_wait();
                require(!map.take(cpu % cpus) && !map.size(), "sparse exhaustion");
                phase.arrive_and_wait();
                auto &remote = held[(cpu + 1) % workers];
                if (round % 3)
                    map.give_many(remote, frames / workers);
                else
                    for (auto frame : remote)
                        map.give(frame);
                phase.arrive_and_wait();
                require(map.size() == frames && map.under_pressure(cpu % cpus, frames),
                        "sparse ownership restored");
                phase.arrive_and_wait();
            }
        });
    }
}

struct DenseMetadata {
    static inline kernel::index::FrameBand bands[fixture_cpus + 1]{};

    static auto &band(u64 group) { return bands[group]; }
};

void many_arenas() {
    constexpr unsigned width = kernel::index::FrameBand::width;
    kernel::index::FrameBands<DenseMetadata> map;
    map.initialize(fixture_cpus);
    map.seed(width, width * (fixture_cpus + 1));
    u64 held[fixture_cpus]{};
    for (unsigned i = 0; i < fixture_cpus; ++i) {
        // Spread one mixed batch across several CPU words.
        const auto cpu = i * 64 % fixture_cpus;
        held[i] = map.take(cpu);
        require(held[i] && held[i] / width % fixture_cpus == cpu, "wrong arena ownership");
    }
    map.give_many(held, fixture_cpus);
    require(map.size() == width * fixture_cpus, "mixed arena count");
    for (unsigned i = 0; i < fixture_cpus; ++i)
        require(map.take(i * 64 % fixture_cpus) == held[i], "frame returned to wrong arena");

    // A single owner takes the direct path, including an empty batch.
    map.give_many(nullptr, 0);
    u64 band[width]{held[0]};
    for (unsigned i = 1; i < width; ++i)
        band[i] = map.take(0);
    map.give_many(band, width);
    u64 seen{};
    for (unsigned i = 0; i < width; ++i) {
        const auto frame = map.take(0);
        require(frame / width == fixture_cpus, "frame outside the returned band");
        seen |= u64{1} << (frame % width);
    }
    require(seen == ~u64{} && map.size() == (fixture_cpus - 1) * (width - 1),
            "lost frame in single-owner batch");
}

void empty() {
    for (auto count : references)
        require(!count, "frame leaked");
    require(!Region::count(), "object leaked");
    budget = -1;
}

constexpr bool return_paths() {
    kernel::arch::Frame frame{};
    frame.vector = kernel::arch::syscall_vector;
    frame.rcx = frame.rip = 0x1000;
    frame.rsp = user_end - 8;
    frame.cs = 35;
    frame.ss = 27;
    frame.r11 = frame.flags = 0x202;
    if (!frame.can_sysret())
        return false;
    const auto slow = [&](auto mutate) {
        auto candidate = frame;
        mutate(candidate);
        return !candidate.can_sysret();
    };
    return slow([](auto &f) { f.rcx = f.rip = user_end; }) &&
           slow([](auto &f) { f.rsp = user_end; }) &&
           slow([](auto &f) { f.r11 = f.flags = 0x302; }) &&
           slow([](auto &f) { f.r11 = f.flags = 0x10202; }) && slow([](auto &f) { ++f.rcx; }) &&
           slow([](auto &f) { ++f.r11; }) &&
           slow([](auto &f) { f.vector = kernel::arch::timer_vector; });
}

static_assert(return_paths());

void owners() {
    static_assert(!std::is_copy_constructible_v<OwnedFrame> && sizeof(OwnedFrame) == sizeof(u64));
    static_assert(!std::is_copy_constructible_v<Space>);
    u32 actions = 0;
    {
        ScopeExit always{[&] { ++actions; }};
        ScopeExit cancel{[&] { actions += 5; }};
        cancel.release();
        OwnedFrame b(allocate());
        const auto two = b.get();
        u64 one{};
        {
            OwnedFrame source(allocate());
            one = source.get();
            b = std::move(source);
        }
        require(b.get() == one && refs(one) == 1 && !refs(two), "move assignment");
        b.reset(b.get());
        require(refs(one) == 1, "reset to self");
        OwnedFrame c(b.release());
        require(!b && c.get() == one, "explicit transfer");
    }
    require(actions == 1, "scope cleanup");
}

// Exercise every allocator failure from the first area through both resident
// ring pages. A caller that returns early must leave no mapped prefix.
bool install(int limit) {
    Space space;
    require(space.create(false), "space creation");
    budget = limit;
    auto build = [&] {
        Reservation pending(space, user_min);
        if (!pending.append(3 * page_size, Access::read_write, Use::thread) ||
            !pending.append(page_size, Access::none, Use::guard) ||
            !pending.append(8 * page_size, Access::read_write, Use::thread) ||
            !pending.append(page_size, Access::none, Use::guard))
            return false;
        const auto sq = pending.cursor();
        Reservation rings(space, sq);
        if (!rings.append(page_size, Access::read_write, Use::ring) ||
            !rings.append(page_size, Access::read, Use::ring) || !space.physical(sq) ||
            !space.physical(sq + page_size))
            return false;
        rings.commit();
        pending.commit();
        return true;
    };
    const auto ok = build();
    require(bool(space.lookup(user_min)) == ok, "partial stack reservation");
    require(bool(space.lookup(user_min + 14 * page_size)) == ok, "partial queue reservation");
    if (!ok)
        require(free_count() == frame_count - 2, "reservation retained a frame");
    return ok;
}

void residency_storage() {
    const auto before = free_count();
    const auto saved = online;
    ScopeExit restore{[&] {
        online = saved;
        budget = -1;
    }};
    PageTable table;
    online = 64;
    budget = 1;
    require(table.create() && free_count() + 1 == before, "inline residency allocation");
    table.destroy();

    // One root, one tail slab and up to four directly indexed pages.
    struct Case {
        unsigned cpus, frames;
    };

    constexpr Case cases[]{{65, 2}, {128, 2}, {255, 2}, {256, 2}, {257, 3}, {65536, 6}};
    for (const auto [count, frames] : cases) {
        online = count;
        for (unsigned i = 0; i < frames; ++i) {
            budget = i;
            require(!table.create() && !table.root() && free_count() == before,
                    "failed residency growth kept its root");
        }
        budget = frames;
        require(table.create() && free_count() + frames == before, "residency segment allocation");
        table.residents.enter(count - 1);
        require(table.residents.readers(), "lost high CPU residency");
        table.residents.leave(count - 1);
        table.destroy();
        require(free_count() == before, "residency segment leak");
    }
}

void retained_storage() {
    using abi::PageOp;
    for (const u64 count : {2ull, 512ull, 513ull, (1ull << 31) + 37}) {
        Space first, replacement;
        const auto bytes = count * page_size;
        auto object = Region::create(bytes);
        require(object && first.create(false) && replacement.create(true), "exclusive storage");
        object->exclusive = true;
        const auto base = user_min;
        const auto last = base + bytes - page_size;
        require(first.map({.address = base}, object, Access::read_write) == base &&
                    replacement.map({}, object, Access::read_write) ==
                        std::unexpected(Status::busy) &&
                    first.unmap(base, page_size) == Status::denied &&
                    first.protect(base, bytes, Access::read) == Status::denied,
                "exclusive storage exposed an alias");
        const auto before = free_count();
        int n = 0;
        for (;; ++n) {
            budget = n;
            auto rc = first.storage_page(last, PageOp::populate);
            budget = -1;
            if (rc)
                break;
            require(n < 16 && rc == std::unexpected(Status::no_memory) &&
                        first.storage_page(base, PageOp::next) ==
                            std::unexpected(Status::missing) &&
                        free_count() == before,
                    "failed populate retained a page or a partial path");
        }
        require(n && first.storage_page(base, PageOp::populate) == base &&
                    first.storage_page(base, PageOp::discard) == 0 &&
                    first.storage_page(base, PageOp::next) == last,
                "sparse cursor lost the last page");
        *direct(first.physical(last, Access::write)) = 71;
        first.destroy();
        pressure = true;
        require(replacement.map({.address = base}, object, Access::read_write) == base &&
                    replacement.storage_page(base, PageOp::next) == last &&
                    *direct(replacement.physical(last)) == 71,
                "retained pages lost across replacement");
        require(replacement.storage_page(base, PageOp::populate) ==
                    std::unexpected(Status::no_memory),
                "new storage consumed the recovery reserve");
        pressure = false;
        require(replacement.storage_page(last, PageOp::discard) == 0 &&
                    replacement.storage_page(last, PageOp::next) ==
                        std::unexpected(Status::missing) &&
                    replacement.storage_page(last, PageOp::populate) == last &&
                    !*direct(replacement.physical(last)),
                "discard exposed an old page");
        require(replacement.unmap(base, bytes) == Status::ok &&
                    replacement.map({.address = base}, object, Access::read_write) == base,
                "exclusive owner survived full unmap");
    }
}

void split() {
    Space space;
    require(space.create(false), "space creation");
    constexpr auto start = 16 * page_size;
    auto backing = Region::create(5 * page_size);
    require(backing && space.map({.address = start}, backing, Access::read_write) == start,
            "shared range");
    for (usize i = 2; i < Areas::capacity; ++i) {
        const auto base = (32 + i * 2) * page_size;
        require(space.insert({base, base + page_size, Access::read, Access::read, Use::image}) ==
                    Status::ok,
                "fill slab");
    }
    // The only spare slot is consumed by the first of two required splits.
    budget = 0;
    const auto middle = start + page_size;
    require(space.protect(middle, 3 * page_size, Access::read) == Status::no_memory,
            "split budget");
    const auto *original = space.lookup(middle);
    require(original && original->begin == start && original->end == start + 5 * page_size &&
                original->access == Access::read_write && backing->refs == 2,
            "atomic failed split");
    require(space.protect(start, page_size, Access::read) == Status::ok && backing->refs == 3,
            "lost reserved slot");
    require(space.protect(start, 5 * page_size, Access::read_write) == Status::ok &&
                backing->refs == 2,
            "merged reference");
}

void detach_run(unsigned count) {
    Space space;
    require(space.create(false), "interval removal space");
    constexpr u64 size = 3 * page_size;
    const auto end = user_min + size * count;
    for (u64 base = user_min; base < end; base += size)
        require(space.insert({base, base + size, Access::read_write, Access::read_write,
                              Use::anonymous}) == Status::ok,
                "interval insertion");
    // Split both ends while retaining earlier and later neighbors.
    const auto low = user_min + size + page_size, high = end - size - page_size;
    RetiredAreas removed;
    require(space.unmap(low, high - low, false, &removed) == Status::ok, "detach middle run");
    auto cursor = low;
    for (auto *area = removed.first(); area; area = area->next) {
        require(area->begin == cursor && area->end <= high && !space.lookup(cursor),
                "detached interval chain");
        cursor = area->end;
    }
    require(cursor == high && space.lookup(low - 1) && space.lookup(high) &&
                space.find(high - low) == low,
            "interval boundaries and gap");
    require(space.insert({low, high, Access::read_write, Access::read_write, Use::anonymous}) ==
                    Status::ok &&
                space.unmap(user_min, end - user_min) == Status::ok && !space.lookup(user_min) &&
                !space.lookup(end - 1),
            "detach complete run");
}

void many_areas() {
    Space space;
    require(space.create(false), "large space creation");
    constexpr usize count = 1025;
    const Area *original{};
    for (usize i = 0; i < count; ++i) {
        const auto base = (1 + 2 * i) * page_size;
        auto object = Region::create(page_size);
        require(object && space.map({.address = base}, object, Access::read_write) == base,
                "grow VMA and region pools");
        if (!i)
            original = space.lookup(base);
    }
    require(Region::count() == count && space.lookup(user_min) == original,
            "stable addresses across VMA promotion");
    budget = 0;
    for (usize i = 0; i < count; ++i) {
        const auto base = (1 + 2 * ((i * 127) % count)) * page_size;
        require(space.unmap(base, page_size) == Status::ok && Region::count() == count - i - 1 &&
                    !space.lookup(base),
                "release sparse VMA and last region reference");
    }
}

void independent() {
    Space space;
    require(space.create(false), "space creation");
    for (usize i = 0; i < Areas::capacity; ++i)
        require(space.map({.length = page_size}, {}, Access::all) == (i + 1) * page_size,
                "consecutive mappings");
    budget = 0;
    constexpr auto base = 2 * page_size;
    require(space.protect(base, page_size, Access::read) == Status::ok &&
                space.protect(base, page_size, Access::read_write) == Status::ok &&
                space.lookup(base)->begin == base && space.lookup(base)->end == base + page_size,
            "protection merged independent owners");
    require(space.unmap(base, page_size) == Status::ok && !space.lookup(base) &&
                space.lookup(base - 1) && space.lookup(base + page_size),
            "independent unmap under pressure");
}

void distant_owner() {
    owner_cpu = fixture_cpus - 1;
    auto region = Region::create(page_size);
    auto item = Pool<Area>::take();
    require(region && Region::count() == 1 && item && Pool<Area>::owner(item.get()) == owner_cpu,
            "high CPU slab ownership");
    const auto free = free_count();
    auto &directory = region->waits;
    require(!directory.lookup(0) && directory.install(0) && free_count() + 1 == free,
            "lazy shared wait storage");
    auto &events = counters.local();
    owner_cpu = 0;
    require(&counters.local() != &events, "aliased CPU counters");
    // Both objects return to the original arena from a remote CPU.
}

void pools() {
    using Areas = Pool<Area>;
    constexpr auto cpus = workers_per_test;
    const auto before = free_count();
    {
        auto local = Areas::take();
        require(local && free_count() + 1 == before, "local slab allocation");
        budget = 0;
        owner_cpu = cpus - 1;
        auto remote = Areas::take();
        require(remote && free_count() + 1 == before, "borrow a slot under pressure");
        budget = -1;
        owner_cpu = 0;
    }
    require(free_count() == before, "return remote slot");
    {
        Areas::Item full[Areas::capacity];
        for (auto &item : full) {
            item = Areas::take();
            require(bool(item), "fill a slab");
        }
        full[0]->offset = 1;
        return_during_growth = &full[0];
        auto item = Areas::take();
        require(item && !item->offset && !full[0] && free_count() + 1 == before,
                "missed a concurrent return or kept a redundant frame");
    }
    constexpr unsigned count = 2 * Areas::capacity + 1;
    Areas::Item items[cpus][count];
    std::barrier sync(cpus);
    std::jthread workers[cpus];
    for (unsigned cpu = 0; cpu < cpus; ++cpu) {
        workers[cpu] = std::jthread([&, cpu] {
            owner_cpu = cpu;
            for (unsigned round = 1; round <= 128; ++round) {
                for (unsigned i = 0; i < count; ++i) {
                    auto item = Areas::take();
                    require(item && !item->offset, "initialized remote slot");
                    item->offset = (u64(round) << 32) | (cpu * count + i);
                    items[cpu][i] = std::move(item);
                }
                sync.arrive_and_wait();
                // Returns from several CPUs race owner allocations, including
                // the last slot on a slab and the first slot after rollover.
                for (unsigned i = 0; i < count; ++i) {
                    const auto peer = (cpu + i + round) % cpus;
                    auto &item = items[peer][i];
                    require(item->offset == ((u64(round) << 32) | (peer * count + i)),
                            "unique slot ownership");
                    item.reset();
                    auto extra = Areas::take();
                    require(extra && !extra->offset, "concurrent fresh slot");
                }
                sync.arrive_and_wait();
            }
        });
    }
    for (auto &w : workers)
        w.join();
    require(free_count() == before, "leaked arena slab");
}

void shared_publication() {
    constexpr unsigned cpus = workers_per_test;
    // Cover the inline, direct, multi-level and sparse representations,
    // including the last valid page and missing sibling subtrees.
    constexpr u64 lengths[] = {1, 2, 512, 513, 1024, 1025, 524288, 524289, 1ull << 34};
    require(!Region::create(0) && !Region::create(1) && !Region::create(user_end + page_size),
            "bad region length");
    for (auto count : lengths) {
        auto region = Region::create(count * page_size);
        require(region && !region->frame(count * page_size, true), "shared bounds");
        std::barrier phase(cpus);
        u64 answers[cpus]{};
        std::jthread workers[cpus];
        for (unsigned cpu = 0; cpu < cpus; ++cpu) {
            workers[cpu] = std::jthread([&, cpu, ref = region] {
                owner_cpu = cpu;
                for (unsigned round = 0; round < 256; ++round) {
                    auto page = (count - 1) * (round % 24) / 23;
                    const auto offset = page * page_size;
                    phase.arrive_and_wait();
                    auto pa = ref->frame(offset, true);
                    require(pa != 0 && !*direct<u64>(pa), "uninitialized shared frame");
                    answers[cpu] = pa;
                    phase.arrive_and_wait();
                    require(answers[0] == pa && ref->frame(offset, false) == pa,
                            "duplicate shared publication or stale resident read");
                    if (count > 1)
                        require(ref->frame(count * page_size - 1, false) ==
                                    ref->frame((count - 1) * page_size, false),
                                "inconsistent last page");
                }
            });
        }
        for (auto &w : workers)
            w.join();
        require(region->refs == 1, "shared worker retained a reference");
    }
}

void sparse_rollback() {
    auto region = Region::create(user_end);
    require(bool(region), "sparse reservation");
    for (int limit : {0, 1}) {
        const auto before = free_count();
        budget = limit;
        require(!region->frame(0, true) && !region->frame(0, false) && free_count() == before,
                "failed directory kept a frame");
    }
    budget = 2;
    require(region->frame(0, true) && !budget, "first sparse frame");
    // Try each insertion with just one frame. The first collision in each
    // partition must discard its pending leaf if the data page cannot fit.
    constexpr unsigned count = 512;
    u64 offsets[count]{}, values[count]{};
    // Force a long common path in the production permutation. A successful
    // insertion must never replace a previously published cell.
    for (u64 page = 0, key = 0; key < count; ++page) {
        const auto product = page * 0x9e3779b97f4a7c15ull;
        if (!((product ^ (product >> 32)) & 4095))
            offsets[key++] = page * page_size;
    }
    unsigned failures = 0;
    for (unsigned i = 0; i < count; ++i) {
        const auto offset = offsets[i];
        if (i) {
            const auto before = free_count();
            budget = 1;
            require(!region->frame(offset, false) && budget == 1, "lookup allocated");
            if (!region->frame(offset, true)) {
                require(free_count() == before && !region->frame(offset, false),
                        "retained a partial sparse leaf");
                ++failures;
            }
        }
        budget = -1;
        values[i] = region->frame(offset, true);
        require(values[i] && !*direct<u64>(values[i]), "sparse insertion");
        *direct<u64>(values[i]) = i + 1;
    }
    require(failures >= 2, "no sparse collisions");
    for (unsigned i = 0; i < count; ++i) {
        const auto frame = region->frame(offsets[i], false);
        require(frame == values[i] && *direct<u64>(frame) == i + 1, "sparse rollback identity");
    }

    region = {};
    empty();
    region = Region::create(user_end);
    require(bool(region), "sparse race");
    constexpr auto cpus = workers_per_test;
    std::barrier gate(cpus);
    std::jthread threads[cpus];
    for (unsigned cpu = 0; cpu < cpus; ++cpu) {
        threads[cpu] = std::jthread([&, cpu, ref = region] {
            owner_cpu = cpu;
            gate.arrive_and_wait();
            for (unsigned n = 0; n < count; ++n) {
                const auto key = (n + cpu * count / cpus) % count;
                const auto frame = ref->frame(offsets[key], true);
                require(frame && ref->frame(offsets[key], false) == frame,
                        "existing sparse key lost during growth");
                if (n < count / cpus)
                    values[key] = frame;
            }
            gate.arrive_and_wait();
            for (unsigned n = 0; n < count; ++n)
                require(ref->frame(offsets[n], false) == values[n], "inconsistent sparse frame");
        });
    }
}

void retirement() {
    static_assert(!std::is_copy_constructible_v<Retirement>);
    static_assert(!std::is_copy_constructible_v<RetiredAreas>);
    PageTable table;
    require(table.create(), "retirement root");
    const auto before = free_count();
    // The worst case detaches six ancestors at a 512 GiB boundary.
    constexpr auto count = Retirement::guaranteed_leaves;
    constexpr auto base = (1ull << 39) - page_size;
    constexpr auto size = count * page_size;
    for (unsigned i = 0; i < count; ++i)
        require(table.insert(base + i * page_size, allocate(), Access::read_write, true),
                "retirement setup");
    simulate_remote = true;
    budget = 0;
    {
        Retirement retired{table, base, base + size, Access::read, false};
        require(pending && published_count == count, "batched protection");
    }
    require(!pending, "protect left a request pending");
    {
        Retirement retired{table, base, base + size, Access::none, true};
        require(pending && !published_count && !table.acquire(base, false, false),
                "unlink before flushing cached ancestors");
        require(free_count() + count + 6 == before, "early release during invalidation");
    }
    require(!pending && free_count() == before, "release after remote acknowledgments");
    // One more private leaf overflows the batch after both halves
    // of the tree have been detached. Revoke once, even across flushes.
    for (const auto extent : {count + 1, FrameBatch::capacity * 3}) {
        budget = -1;
        const auto old_drains = drains, old_batches = batches;
        for (unsigned i = 0; i < extent; ++i)
            require(table.insert(base + i * page_size, allocate(), Access::read_write, true),
                    "overflow setup");
        budget = 0;
        {
            Retirement retired{table, base, base + extent * page_size, Access::none, true};
            const auto returned = ((extent + 6 - 1) / count) * count;
            require(free_count() + extent + 6 == before + returned, "partial retirement stream");
            require(!pending && drains == old_drains + 1 && batches == old_batches,
                    "wrong overflow barrier");
        }
        require(free_count() == before, "overflow left a frame behind");
    }
    budget = -1;
    Space space;
    require(space.create(false), "retirement space");
    auto backing = Region::create(page_size);
    require(backing && space.map({.address = base}, backing, Access::read_write) == base,
            "retirement shared word");
    const auto pa = space.physical(base);
    require(pa != 0, "resident shared word");
    backing = {};
    {
        RetiredAreas removed;
        require(space.unmap(base, page_size, false, &removed) == Status::ok && !pending &&
                    !space.lookup(base) && refs(pa) && Region::count() == 1,
                "wait identity held until cancellation");
    }
    require(!Region::count() && !refs(pa), "shared word reclaimed");
    simulate_remote = false;
}

void unchanged_translations() {
    constexpr auto base = 1ull << 40;
    constexpr auto length = 128 * page_size;
    Space space;
    require(space.create(false) &&
                space.map({.length = length, .address = base}, {}, Access::read_write) == base,
            "untouched reservation");
    simulate_remote = true;
    const auto old_drains = drains;
    const auto old_batches = batches;
    require(space.unmap(base, length) == Status::ok && drains == old_drains &&
                batches == old_batches,
            "empty reservation forced an eviction");
    require(space.map({.length = length, .address = base}, {}, Access::read_write) == base,
            "reuse empty range");
    const auto last = base + length - page_size;
    const auto pa = space.physical(last, Access::write);
    require(pa && space.protect(last, page_size, Access::read) == Status::ok && !pending &&
                batches == old_batches + 1 && published_base == last && published_count == 1,
            "single changed translation");
    require(space.protect(last, page_size, Access::read) == Status::ok &&
                space.protect(last, page_size, Access::read, true) == Status::ok &&
                space.protect(last, page_size, Access::read_write) == Status::denied &&
                space.protect(last, 2 * page_size, Access::read) == Status::missing &&
                batches == old_batches + 1,
            "same access must check holes, seal the range and avoid redundant IPIs");
    require(space.unmap(base, length) == Status::ok && drains == old_drains &&
                batches == old_batches + 2 && !pending && !published_count && !refs(pa),
            "sparse unmap must retire detached tables without evicting the root");
    simulate_remote = false;
}

void partial_downgrade() {
    constexpr auto base = 1ull << 39;
    constexpr auto target = 2 * base + (1ull << 21) - page_size;
    PageTable parent;
    PageTable child;
    require(parent.create() && child.create(), "sharing roots");
    const auto first = allocate(), second = allocate();
    require(parent.insert(base, first, Access::read_write, true) &&
                parent.insert(base + page_size, second, Access::read_write, true),
            "sharing source");
    // The second target needs a fourth table frame. Fail after downgrading
    // only the first source leaf. Rollback must wait for that leaf alone.
    budget = 3;
    simulate_remote = true;
    const auto before = batches;
    {
        PageTable::Sharing sharing(parent);
        require(!sharing.copy(base, base + 2 * page_size, child, target, Access::read_write) &&
                    !pending && refs(first) == 2 && refs(second) == 1,
                "partial share failed at the wrong point");
    }
    require(!pending && batches == before + 1 && published_base == base && published_count == 1,
            "partial downgrade did not finish before rollback");
    budget = -1;
    {
        PageTable::Sharing sharing(parent);
        require(sharing.copy(base, base + page_size, child, target - page_size, Access::read),
                "share an already read-only leaf");
    }
    require(batches == before + 1 && !pending, "repeated COW issued another batch");
    pressure = true;
    watermark_reads = 0;
    require(parent.acquire(base, false, false) == first &&
                parent.acquire(base + page_size, true, false) == second && !watermark_reads,
            "resident access checked allocator pressure");
    require(parent.acquire(base, true, false) == std::unexpected(Status::no_memory) &&
                watermark_reads == 1 && refs(first) == 3,
            "failed COW did not preserve the old frame");
    pressure = simulate_remote = false;
}

void table_occupancy() {
    static_assert(!std::is_copy_constructible_v<PageTable>);
    constexpr auto base = 1ull << 39;
    constexpr auto span = 512 * page_size;
    OwnedFrame frame(allocate());
    PageTable tree;
    auto change = [&](u64 from, u64 to, Access access, bool erase) {
        Retirement retired{tree, from, to, access, erase};
    };
    require(tree.create() && !tree.create(), "page tree lifecycle");
    const auto baseline = free_count();

    // No partial subtree may remain on failure at any of the three levels.
    for (int limit = 0; limit < 3; ++limit) {
        budget = limit;
        require(!tree.insert(base, frame.get(), Access::read, false) && free_count() == baseline,
                "page table allocation rollback");
    }
    budget = -1;
    for (unsigned i = 0; i < 512; ++i) {
        auto access = i % 2 ? Access::none : Access::read;
        require(tree.insert(base + i * page_size, frame.get(), access, false), "fill leaf table");
    }
    const auto last = base + span - page_size;
    require(free_count() + 3 == baseline && !tree.insert(last, frame.get(), Access::read, false) &&
                !tree.acquire(last, false, false),
            "protected leaf still occupies its slot");
    change(base, last, Access::none, true);
    require(free_count() + 3 == baseline, "protected leaf keeps ancestors");
    change(last, base + span, Access::read, false);
    require(tree.acquire(last, false, false) == frame.get(), "restore last leaf");
    change(last, base + span, Access::none, true);
    require(free_count() == baseline, "last leaf releases all ancestors");

    // Offset the copy by one page so its target table changes independently
    // of the source. Mix present, inaccessible and never-faulted slots.
    constexpr auto target = 2 * base + page_size;
    constexpr auto count = 1025u;
    constexpr auto length = count * page_size;
    unsigned mapped = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (i % 7 == 3)
            continue;
        retain(frame.get());
        require(tree.insert(base + i * page_size, frame.get(),
                            i % 2 ? Access::none : Access::read_write, true),
                "sparse COW setup");
        ++mapped;
    }
    {
        PageTable::Sharing sharing(tree);
        require(sharing.copy(base, base + length, tree, target, Access::none) &&
                    refs(frame.get()) == 1 + 2 * mapped,
                "COW across non-aligned table boundaries");
    }
    change(base, base + length, Access::none, true);
    for (unsigned i = 0; i < count; ++i)
        require(tree.acquire(target + i * page_size, false, false) ==
                    std::unexpected(Status::missing),
                "resident snapshot ignored access downgrade");
    change(target, target + length, Access::read, false);
    for (unsigned i = 0; i < count; ++i) {
        const auto expected = i % 7 == 3 ? 0 : frame.get();
        require(tree.acquire(target + i * page_size, false, false).value_or(0) == expected,
                "copied sparse slot");
    }
    change(target, target + length, Access::none, true);
    require(free_count() == baseline && unique(frame.get()), "bulk leaf pruning");
}

bool snapshot(int limit) {
    constexpr auto start = 1ull << 40;
    constexpr auto span = (1ull << 21) + page_size;
    Space space;
    require(space.create(false) &&
                space.map({.length = span, .address = start}, {}, Access::all) == start,
            "sparse snapshot source");
    auto first = space.physical(start, Access::write);
    auto last = space.physical(start + span - page_size, Access::write);
    require(first && last, "source frames");
    const auto remaining = free_count();
    budget = limit;
    auto copy = space.snapshot(start, span);
    if (copy) {
        require(*copy == user_min && refs(first) == 2 && refs(last) == 2, "snapshot ownership");
        require(space.unmap(*copy, span) == Status::ok, "snapshot unmap");
    } else {
        require(copy.error() == Status::no_memory && !space.lookup(user_min), "partial snapshot");
    }
    require(refs(first) == 1 && refs(last) == 1 && free_count() == remaining &&
                space.physical(start, Access::write) == first,
            "COW rollback");
    return copy.has_value();
}
} // namespace

namespace kernel {
unsigned arch::cpu_count() {
    return online;
}

unsigned arch::cpu() {
    return owner_cpu;
}

[[noreturn]] void panic(const char *reason) {
    std::fprintf(stderr, "kernel panic: %s\n", reason);
    std::abort();
}
} // namespace kernel

namespace kernel::vm {
void initialize_frame_arenas(unsigned) {}

u64 kernel_root() {
    return address(0);
}

bool under_pressure() {
    ++watermark_reads;
    return pressure;
}

void Residency::revoke() {
    require(!pending, "revoke while invalidating");
    ++drains;
}

unsigned Residency::issue(u64 first, usize count) {
    require(!pending, "overlapping batch");
    ++batches;
    published_base = first;
    published_count = count;
    pending = simulate_remote;
    return pending ? online - 1 : 0;
}

void Residency::finish(unsigned targets) {
    require(pending && targets == online - 1, "unpaired finish");
    pending = false;
}

void Residency::replace(u64, u64 &translation, u64 value) {
    translation = value;
}

usize free_count() {
    usize n = 0;
    for (unsigned i = 1; i < frame_count; ++i)
        n += !references[i];
    return n;
}

u64 allocate() {
    if (auto *item = std::exchange(return_during_growth, nullptr))
        item->reset();
    std::lock_guard guard(frame_guard);
    if (!budget)
        return 0;
    if (budget > 0)
        --budget;
    for (unsigned i = 1; i < frame_count; ++i) {
        if (!references[i]) {
            references[i] = 1;
            std::memset(&pages[i], 0, page_size);
            return address(i);
        }
    }
    return 0;
}

u64 metadata_frame() {
    return allocate();
}

void release_metadata(u64 pa) {
    release(pa);
}

u64 duplicate(u64 source) {
    auto pa = allocate();
    if (pa)
        std::memcpy(direct(pa), direct(source), page_size);
    return pa;
}

void retain(u64 pa) {
    require(refs(pa) != 0, "retain after free");
    ++refs(pa);
}

void FrameBatch::flush() {
    for (unsigned i = 0; i < count_; ++i)
        release(frames_[i]);
    count_ = 0;
}

void release(u64 pa) {
    std::lock_guard guard(frame_guard);
    require(refs(pa) != 0, "double release");
    --refs(pa);
}

bool unique(u64 pa) {
    return refs(pa) == 1;
}
} // namespace kernel::vm

int main() {
    initialize_cpus(fixture_cpus);
    Pool<Area>::initialize(fixture_cpus);
    distant_owner();
    empty();
    residency_storage();
    reference_drops();
    frame_bands();
    many_arenas();
    owners();
    empty();
    retained_storage();
    empty();
    split();
    empty();
    detach_run(8);
    empty();
    detach_run(192);
    empty();
    many_areas();
    empty();
    independent();
    empty();
    pools();
    empty();
    shared_publication();
    empty();
    sparse_rollback();
    empty();
    retirement();
    empty();
    unchanged_translations();
    empty();
    partial_downgrade();
    empty();
    table_occupancy();
    empty();
    for (auto scenario : {install, snapshot}) {
        int limit = 0;
        while (!scenario(limit)) {
            empty();
            require(++limit < 20, "unreachable success path");
        }
        require(limit > 1, "failure injection was ineffective");
        empty();
    }
    std::puts("parallel frames, ownership, page tables, partial allocation, range split and COW "
              "rollback passed");
}
