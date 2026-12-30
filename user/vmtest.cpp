#include "protocol.hpp"
#include <xc/heap.hpp>
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;

bool sparse() {
    constexpr u64 span = 1ull << 40;
    constexpr u64 alignment = 1ull << 21;
    const auto before = statistics();
    auto memory = Mapping::create({.length = span, .alignment = alignment, .phase = page_size});
    if (!memory || memory.value.address() % alignment != page_size)
        return false;
    const auto reserved = statistics();
    auto *data = memory.value.data<volatile u8>();
    if (data[0] || data[span - 1])
        return false;
    data[0] = 19;
    data[span - 1] = 37;
    auto resident = statistics();
    if (resident.free_pages >= reserved.free_pages ||
        resident.demand_faults < reserved.demand_faults + 2 ||
        before.free_pages > resident.free_pages + 16)
        return false;
    const auto address = memory.value.address();
    if (map_range({.length = page_size, .address = address}).status != Status::conflict ||
        protect_range(address, page_size, Access::all) != Status::invalid ||
        protect_range(address, page_size, Access::none) != Status::ok ||
        detail::invoke(abi::Call::stats, address) != i32(Status::fault) ||
        protect_range(address, page_size, Access::read_write) != Status::ok || data[0] != 19 ||
        data[span - 1] != 37)
        return false;
    memory.value.reset();
    return statistics().free_pages == before.free_pages;
}

bool pieces() {
    auto range = map_range({.length = 5 * page_size});
    if (!range || !range.value)
        return false;
    auto base = range.value;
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
    if (!replacement || replacement.value != middle || data[2 * page_size] ||
        protect_range(base, 5 * page_size, Access::read_write) != Status::ok)
        return false;
    data[page_size] = 6;
    return unmap_range(base, 5 * page_size) == Status::ok &&
           unmap_range(base, page_size) == Status::missing &&
           map_range({.length = 1}).status == Status::invalid &&
           map_range({.length = page_size, .alignment = 3 * page_size}).status == Status::invalid &&
           map_range({.length = page_size, .address = ~u64{} - page_size + 1}).status ==
               Status::invalid &&
           unmap_range(detail::address(&environment()), page_size) == Status::denied &&
           protect_range(detail::address(current_rings().completions), page_size,
                         Access::read_write) == Status::denied;
}

bool objects() {
    constexpr u64 pages = 1ull << 25;
    auto object = create_memory(pages);
    if (!object)
        return false;
    auto first = Mapping::map(object.value.get(), true);
    auto alias = Mapping::create({.length = page_size,
                                  .offset = (pages - 1) * page_size,
                                  .memory = object.value.get(),
                                  .access = Access::read});
    if (!first || !alias || first.value.size() != pages * page_size ||
        first.value.snapshot().status != Status::denied ||
        Mapping::create({.length = 2 * page_size,
                         .offset = (pages - 1) * page_size,
                         .memory = object.value.get()})
                .status != Status::invalid)
        return false;
    object.value.reset();
    auto *p = first.value.data<volatile u8>();
    p[(pages - 1) * page_size] = 0xab;
    p[0] = 0xcd;
    if (*alias.value.data<volatile u8>() != 0xab || p[0] != 0xcd)
        return false;
    first.value.reset();
    return *alias.value.data<volatile u8>() == 0xab &&
           alias.value.protect(Access::read_execute) == Status::denied;
}

bool snapshots() {
    auto source = Mapping::allocate(4);
    if (!source)
        return false;
    auto *a = source.value.data<volatile u8>();
    a[0] = 23;
    a[page_size] = 91;
    a[2 * page_size] = 100;
    if (protect_range(source.value.address() + page_size, page_size, Access::read) != Status::ok)
        return false;
    auto before = statistics().cow_copies;
    auto copy = source.value.snapshot();
    if (!copy)
        return false;
    auto *b = copy.value.data<volatile u8>();
    if (a[0] != b[0] || a[page_size] != b[page_size] || statistics().cow_copies != before)
        return false;
    b[0] = 10;
    b[0] = 11;
    if (statistics().cow_copies != before + 1 || a[0] != 23 || b[0] != 11 ||
        detail::invoke(abi::Call::stats, copy.value.address() + page_size) != i32(Status::fault) ||
        copy.value.protect(Access::read_write) != Status::ok ||
        detail::invoke(abi::Call::stats, copy.value.address() + 2 * page_size) != 0 ||
        statistics().cow_copies != before + 2 || a[2 * page_size] != 100)
        return false;
    b[page_size] = 9;
    a[3 * page_size] = 72;
    if (a[page_size] != 91 || b[3 * page_size] || statistics().cow_copies != before + 3)
        return false;
    copy.value.reset();
    a[0] = 51;
    return statistics().cow_copies == before + 3;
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

    auto *large = new Large{117};
    if (detail::address(large) % alignof(Large) || large->value != 117)
        return false;
    delete large;
    u32 count{};
    Small *objects[150];
    for (auto &item : objects)
        item = new Small(count);
    if (count != 150)
        return false;
    for (auto *item : objects)
        delete item;
    for (usize size = 1; size < 8192; size *= 2) {
        auto *bytes = new u8[size];
        memset(bytes, 17, size);
        if (bytes[size - 1] != 17)
            return false;
        delete[] bytes;
    }
    return !count && !allocate_bytes(~usize{}) && !allocate_bytes(3, 7);
}
} // namespace

int app_main(const abi::Startup &startup) {
    if (!startup.load_bias || !startup.phdr || !startup.phnum || !startup.entry)
        return 1;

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
    line("VM PASS");
    return 0;
}
