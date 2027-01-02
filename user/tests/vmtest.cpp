#include "bench/affinity.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/heap.hpp>
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <utility>

namespace {
using namespace services;

[[gnu::noinline]] bool frame_pass(bool measured) {
    constexpr usize pages = 257;
    constexpr usize length = pages * page_size;
    const auto before = statistics().free_pages;
    auto memory = Mapping::create({.length = length});
    if (!memory)
        return false;
    auto *data = memory->data<volatile u64>();
    for (usize i = 0; i < length / sizeof(u64); ++i) {
        if (data[i])
            return false;
        data[i] = ~u64{i};
    }
    if (statistics().free_pages + pages > before || memory->unmap() != Status::ok)
        return false;
    const auto after = statistics().free_pages;
    return !measured || after == before;
}

[[gnu::noinline]] bool sparse_pass(bool measured) {
    constexpr u64 span = 1ull << 40;
    constexpr u64 alignment = 1ull << 21;
    const auto before = statistics();
    auto memory = Mapping::create({.length = span, .alignment = alignment, .phase = page_size});
    if (!memory || memory->address() % alignment != page_size)
        return false;
    const auto reserved = statistics();
    auto *data = memory->data<volatile u8>();
    if (data[0] || data[span - 1])
        return false;
    data[0] = 19;
    data[span - 1] = 37;
    auto resident = statistics();
    if (resident.free_pages >= reserved.free_pages ||
        resident.demand_faults < reserved.demand_faults + 2 ||
        before.free_pages > resident.free_pages + 16)
        return false;
    const auto address = memory->address();
    if (map_range({.length = page_size, .address = address}) != std::unexpected(Status::conflict) ||
        protect_range(address, page_size, Access::all) != Status::invalid ||
        detail::invoke(abi::Call::protect, address, page_size, 0x101) != i32(Status::invalid) ||
        detail::invoke(abi::Call::seal, address, page_size, (1ull << 32) | 3) !=
            i32(Status::invalid) ||
        map_range({.length = page_size, .access = Access(0x81)}) !=
            std::unexpected(Status::invalid) ||
        protect_range(address, page_size, Access::none) != Status::ok ||
        detail::invoke(abi::Call::stats, address) != i32(Status::fault) ||
        protect_range(address, page_size, Access::read_write) != Status::ok || data[0] != 19 ||
        data[span - 1] != 37)
        return false;
    if (memory->unmap() != Status::ok)
        return false;
    const auto after = statistics();
    return !measured || after.free_pages == before.free_pages;
}

bool sparse() {
    // The code or stack of this very test can fault in a private page.
    // Warm the same path first, then require exact frame recovery.
    return sparse_pass(false) && sparse_pass(true);
}

bool pieces() {
    auto range = map_range({.length = 5 * page_size});
    if (!range || !*range)
        return false;
    auto base = *range;
    auto *data = reinterpret_cast<volatile u8 *>(base);
    data[0] = 1;
    data[page_size] = 2;
    data[4 * page_size] = 3;
    auto middle = base + 2 * page_size;
    if (protect_range(base + page_size, 3 * page_size, Access::read) != Status::ok ||
        detail::invoke(abi::Call::stats, middle) != i32(Status::fault) ||
        unmap_range(middle, page_size) != Status::ok ||
        protect_range(base, 5 * page_size, Access::none) != Status::missing ||
        unmap_range(base, 5 * page_size) != Status::missing)
        return false;
    if (data[0] != 1 || data[page_size] != 2 || data[4 * page_size] != 3)
        return false;
    data[0] = 4;
    data[4 * page_size] = 5;
    auto replacement = map_range({.length = page_size, .address = middle});
    if (!replacement || *replacement != middle || data[2 * page_size] ||
        protect_range(base, 5 * page_size, Access::read_write) != Status::ok)
        return false;
    data[page_size] = 6;
    return unmap_range(base, 5 * page_size) == Status::ok &&
           unmap_range(base, page_size) == Status::missing &&
           map_range({.length = 1}) == std::unexpected(Status::invalid) &&
           map_range({.length = page_size, .alignment = 3 * page_size}) ==
               std::unexpected(Status::invalid) &&
           map_range({.length = page_size, .address = ~u64{} - page_size + 1}) ==
               std::unexpected(Status::invalid) &&
           unmap_range(detail::address(&environment()), page_size) == Status::denied &&
           protect_range(detail::address(current_rings().completions), page_size,
                         Access::read_write) == Status::denied;
}

bool objects() {
    constexpr u64 pages = 1ull << 25;
    auto object = create_memory(pages);
    if (!object)
        return false;
    auto first = Mapping::map(object->get(), true);
    auto alias = Mapping::create({.length = page_size,
                                  .offset = (pages - 1) * page_size,
                                  .memory = object->get(),
                                  .access = Access::read});
    if (!first || !alias || first->size() != pages * page_size ||
        first->snapshot() != std::unexpected(Status::denied) ||
        Mapping::create({.length = 2 * page_size,
                         .offset = (pages - 1) * page_size,
                         .memory = object->get()}) != std::unexpected(Status::invalid))
        return false;
    object->reset();
    auto *p = first->data<volatile u8>();
    p[(pages - 1) * page_size] = 0xab;
    p[0] = 0xcd;
    if (*alias->data<volatile u8>() != 0xab || p[0] != 0xcd)
        return false;
    first->reset();
    return *alias->data<volatile u8>() == 0xab &&
           alias->protect(Access::read_execute) == Status::denied;
}

// Force a split in the backing index, then fault through a second view
// after the original handle and mapping have both been released.
bool scattered() {
    constexpr u64 count = 256, pages = 1ull << 25;
    auto object = create_memory(pages);
    if (!object)
        return false;
    auto source = Mapping::map(object->get(), true);
    auto alias = Mapping::map(object->get(), false);
    if (!source || !alias)
        return false;
    object->reset();
    auto offset = [](u64 i) { return (i * 0x145773ull % pages) * page_size; };
    auto *data = source->data<volatile u8>();
    for (u64 i = 0; i < count; ++i)
        data[offset(i)] = u8(i ^ 0x3d);
    source->reset();
    auto *other = alias->data<volatile u8>();
    for (u64 i = 0; i < count; ++i)
        if (other[offset(i)] != u8(i ^ 0x3d))
            return false;
    return true;
}

bool snapshots() {
    auto source = Mapping::allocate(4);
    if (!source)
        return false;
    auto *a = source->data<volatile u8>();
    a[0] = 23;
    a[page_size] = 91;
    a[2 * page_size] = 100;
    if (protect_range(source->address() + page_size, page_size, Access::read) != Status::ok)
        return false;
    auto before = statistics().cow_copies;
    auto copy = source->snapshot();
    if (!copy)
        return false;
    auto *b = copy->data<volatile u8>();
    if (a[0] != b[0] || a[page_size] != b[page_size] || statistics().cow_copies != before)
        return false;
    b[0] = 10;
    b[0] = 11;
    if (statistics().cow_copies != before + 1 || a[0] != 23 || b[0] != 11 ||
        detail::invoke(abi::Call::stats, copy->address() + page_size) != i32(Status::fault) ||
        copy->protect(Access::read_write) != Status::ok ||
        detail::invoke(abi::Call::stats, copy->address() + 2 * page_size) != 0 ||
        statistics().cow_copies != before + 2 || a[2 * page_size] != 100)
        return false;
    b[page_size] = 9;
    a[3 * page_size] = 72;
    if (a[page_size] != 91 || b[3 * page_size] || statistics().cow_copies != before + 3)
        return false;
    copy->reset();
    a[0] = 51;
    return statistics().cow_copies == before + 3;
}

// Exercise the production index through real syscalls. Each odd multiplier
// gives a different permutation of the power-of-two working set.
bool fragmented() {
    constexpr u32 count = 1024;
    constexpr auto stride = 4 * page_size;
    Mapping allocations[count];
    auto range = map_range({.length = count * stride});
    if (!range || unmap_range(*range, count * stride) != Status::ok)
        return false;
    auto address = [&](u32 i) { return *range + (i % count) * stride; };

    const auto start = benchmark::timestamp();
    for (u32 i = 0; i < count; ++i) {
        const auto slot = (251 * i + 19) % count;
        auto base = address(slot);
        auto mapping = Mapping::create({.length = 3 * page_size, .address = base});
        if (!mapping || mapping->address() != base)
            return false;
        allocations[slot] = std::move(*mapping);
        if (!(i % 8))
            *reinterpret_cast<volatile u64 *>(base) = base;
    }
    const auto mapped = benchmark::timestamp();
    for (u32 i = 0; i < count; ++i) {
        auto base = address(761 * i + 23);
        if (protect_range(base + page_size, page_size, Access::read) != Status::ok ||
            map_range({.length = 2 * page_size, .address = base + 2 * page_size}) !=
                std::unexpected(Status::conflict))
            return false;
    }
    const auto split = benchmark::timestamp();
    // A request larger than any interior gap must skip the entire set.
    auto probe = Mapping::allocate(5);
    if (!probe || (probe->address() >= *range && probe->address() < *range + (count - 1) * stride))
        return false;
    probe->reset();
    for (u32 i = 0; i < count; ++i) {
        auto base = address(491 * i + 29);
        if (protect_range(base, 3 * page_size, Access::read_write) != Status::ok ||
            ((i * 491 + 29) % 8 == 19 % 8 && *reinterpret_cast<volatile u64 *>(base) != base) ||
            allocations[(491 * i + 29) % count].unmap() != Status::ok)
            return false;
    }
    const auto finished = benchmark::timestamp();
    auto again = Mapping::create({.length = count * stride, .address = *range});
    if (!again)
        return false;
    Text<144> output;
    output.append("vm ranges=")
        .decimal(count * 3)
        .append(" map_tsc=")
        .decimal((mapped - start) / count)
        .append(" split_conflict_tsc=")
        .decimal((split - mapped) / count)
        .append(" merge_unmap_tsc=")
        .decimal((finished - split) / count);
    line(output.c_str());
    return true;
}

// Use the same number of areas, leaves and syscalls in both layouts.
struct Timing {
    u64 populate{}, erase{};
};

bool leaf_tables(bool sparse, Timing &time) {
    constexpr usize count = 512;
    constexpr usize span = count * page_size;
    const auto stride = sparse ? span : page_size;
    Mapping slots[count];
    auto reservation = Mapping::create({.length = count * stride, .alignment = span});
    if (!reservation)
        return false;
    const auto base = reservation->address();
    if (reservation->unmap() != Status::ok)
        return false;
    const auto start = benchmark::timestamp();
    for (usize i = 0; i < count; ++i) {
        const auto offset = sparse ? (i * 251 % count) * page_size : 0;
        auto page = Mapping::create({.length = page_size, .address = base + i * stride + offset});
        if (!page)
            return false;
        slots[i] = std::move(*page);
        *slots[i].data<volatile u64>() = i;
    }
    const auto mapped = benchmark::timestamp();
    for (usize i = 0; i < count; ++i)
        if (*slots[i].data<volatile u64>() != i || slots[i].unmap() != Status::ok)
            return false;
    time = {mapped - start, benchmark::timestamp() - mapped};
    return true;
}

bool tables() {
    const benchmark::Affinity mask;
    if (!mask || set_affinity(1) != Status::ok)
        return false;
    ScopeExit restore{[&] { (void)mask.apply(); }};
    Timing dense, sparse;
    if (!leaf_tables(false, dense) || !leaf_tables(true, sparse))
        return false;
    auto source = Mapping::allocate(512);
    if (!source)
        return false;
    for (usize i = 0; i < 512; ++i)
        source->data<volatile u8>()[i * page_size] = u8(i);
    const auto start = benchmark::timestamp();
    for (usize i = 0; i < 32; ++i) {
        auto copy = source->snapshot();
        if (!copy || copy->data<volatile u8>()[i * page_size] != u8(i) ||
            copy->unmap() != Status::ok)
            return false;
    }
    const auto share = benchmark::timestamp() - start;
    Text<224> row;
    row.append("TABLES PASS pages=512 snapshots=32 elapsed_tsc=")
        .decimal(dense.populate + dense.erase + sparse.populate + sparse.erase + share)
        .append(" dense_add=")
        .decimal(dense.populate)
        .append(" dense_drop=")
        .decimal(dense.erase)
        .append(" sparse_add=")
        .decimal(sparse.populate)
        .append(" sparse_drop=")
        .decimal(sparse.erase)
        .append(" share=")
        .decimal(share)
        .append('\n');
    return !row.truncated() && print(row) == Status::ok;
}

[[gnu::noinline]] bool heap_pass(bool measured) {
    using Allocation = UniqueResource<u8 *, free_bytes>;
    const auto before = statistics().free_pages;
    // Let the allocator thread finish, join and release all of its
    // storage before the consumer reads and frees the allocations.
    {
        Allocation handed[48];
        Thread worker;
        auto publish = [](void *out) -> i32 {
            auto *items = static_cast<Allocation *>(out);
            for (u32 i = 0; i < 48; ++i) {
                const auto size = 23ul << (i % 7);
                items[i].reset(static_cast<u8 *>(allocate_bytes(size)));
                if (!items[i])
                    return 1;
                memset(items[i].get(), int(i + 1), size);
            }
            return 0;
        };
        if (worker.start_on(publish, handed, cpu_count() - 1) != Status::ok || worker.join() != 0)
            return false;
        for (u32 i = 0; i < 48; ++i)
            if (handed[i].get()[(23ul << (i % 7)) - 1] != i + 1)
                return false;
    }
    // Cross every payload boundary and fill more than two slabs. Returning
    // alternate blocks must preserve all survivors across the next refill.
    constexpr usize header = 16;
    for (usize stride = 64; stride <= page_size / 2; stride *= 2) {
        const usize count = 2 * page_size / stride + 1;
        for (usize bytes : {stride - header, stride - header + 1}) {
            Allocation blocks[2 * page_size / 64 + 1];
            for (unsigned pass = 0; pass < 2; ++pass) {
                for (usize i = 0; i < count; ++i) {
                    if (blocks[i])
                        continue;
                    blocks[i].reset(static_cast<u8 *>(allocate_bytes(bytes)));
                    if (!blocks[i] || detail::address(blocks[i].get()) % alignof(max_align_t))
                        return false;
                    memset(blocks[i].get(), int(i + 1), bytes);
                }
                for (usize i = 0; i < count; ++i)
                    if (*blocks[i] != i + 1 || blocks[i].get()[bytes - 1] != i + 1)
                        return false;
                for (usize i = 0; i < count; i += 2)
                    blocks[i].reset();
            }
        }
    }
    const auto after = statistics().free_pages;
    return !measured || before == after;
}

bool heap() {
    struct alignas(8192) Large {
        u64 value;
    };

    struct Small {
        u32 &counter;

        explicit Small(u32 &count) : counter(count) { ++counter; }

        ~Small() { --counter; }
    };

    {
        UniqueResource<Large *, [](Large *item) { delete item; }> large{new Large{117}};
        if (detail::address(large.get()) % alignof(Large) || large->value != 117)
            return false;
    }
    u32 count{};
    {
        UniqueResource<Small *, [](Small *item) { delete item; }> objects[150];
        for (auto &item : objects)
            item.reset(new Small(count));
        if (count != 150)
            return false;
    }
    for (usize size = 1; size < 8192; size *= 2) {
        UniqueResource<u8 *, [](u8 *data) { delete[] data; }> bytes{new u8[size]};
        memset(bytes.get(), 17, size);
        if (bytes.get()[size - 1] != 17)
            return false;
    }
    // Force both arithmetic rejection and a range the VM cannot place.
    return !count && !allocate_bytes(~usize{}) && !allocate_bytes(3, 7) &&
           !allocate_bytes(usize{1} << 63) && heap_pass(false) && heap_pass(true);
}
} // namespace

int app_main(const abi::Startup &startup) {
    if (!startup.load_bias || !startup.phdr || !startup.phnum || !startup.entry)
        return 1;

    if (equal(startup.arguments(), "tables"))
        return tables() ? 0 : 4;
    if (equal(startup.arguments(), "frames")) {
        const auto mask = affinity();
        if (!mask || set_affinity(1) != Status::ok)
            return 5;
        ScopeExit restore{[&] { (void)set_affinity(mask); }};
        if (!frame_pass(false) || !frame_pass(true))
            return 5;
        line("FRAMES PASS");
        return 0;
    }

    const struct Check {
        const char *name;
        bool (*run)();
    } checks[] = {{"demand paging", sparse},
                  {"partial protection and unmap", pieces},
                  {"shared offsets", objects},
                  {"copy on write", snapshots},
                  {"C++ heap", heap}};

    for (const auto &check : checks) {
        const auto ok = check.run();
        Text<96> text;
        line(text.append(ok ? "PASS " : "FAIL ").append(check.name).c_str());
        if (!ok)
            return 2;
    }
    if (equal(startup.arguments(), "stress") && !scattered()) {
        line("FAIL scattered shared pages");
        return 3;
    }
    if (equal(startup.arguments(), "stress") && !fragmented()) {
        line("FAIL fragmented ranges");
        return 3;
    }
    line("VM PASS");
    return 0;
}
