#include <xc/boot/protocol.hpp>
#include <xc/abi.hpp>
#include <xc/detail/bytes.hpp>
#include "../../tools/archive.hpp"
#include <xc/elf/format.hpp>
#include <xc/elf/root.hpp>
#include "config.hpp"
#include "inventory.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
using namespace xc;

void require(bool condition, const char *what) {
    if (condition)
        return;
    std::fprintf(stderr, "contract failed: %s\n", what);
    std::exit(1);
}

void bytes() {
    u8 expected[256], actual[256];
    for (unsigned n = 0; n <= 144; ++n)
        for (unsigned i = 0; i <= 40; ++i)
            for (unsigned j = 0; j <= 40; ++j) {
                for (usize k = 0; k < sizeof(actual); ++k)
                    expected[k] = actual[k] = k;
                std::memmove(expected + i, expected + j, n);
                detail::move_bytes(actual + i, actual + j, n);
                require(!std::memcmp(actual, expected, sizeof(actual)), "overlapping move");
                std::memset(expected + j, 0x96, n);
                detail::fill_bytes(actual + j, 0x96, n);
                require(!std::memcmp(actual, expected, sizeof(actual)), "unaligned fill");
            }
}

void block_copies() {
    // Cross a page boundary at different source and destination offsets.
    // Compare the entire buffer so stray writes on either side are visible.
    alignas(page_size) std::array<u8, 3 * page_size> seed{}, actual{}, expected{};
    for (usize i = 0; i < seed.size(); ++i)
        seed[i] = u8(i * 37 + (i >> 6));
    constexpr usize sizes[]{abi::max_text,
                            sizeof(abi::Message),
                            sizeof(abi::Submission),
                            1023,
                            1024,
                            1025,
                            page_size / 2,
                            sizeof(abi::Submission) * abi::depth,
                            page_size - 1,
                            page_size,
                            page_size + 1};
    for (auto n : sizes)
        for (auto gap : {1u, 7u, 8u, 15u, 16u, 17u, 24u, 31u, 32u, 33u, 63u}) {
            const auto first = page_size - gap;
            expected.fill(0xa5);
            actual = expected;
            std::memcpy(expected.data() + page_size + 1, seed.data() + first, n);
            detail::copy_forward(actual.data() + page_size + 1, seed.data() + first, n);
            require(actual == expected, "unaligned block copy");
            for (bool right : {false, true}) {
                const auto from = right ? first : page_size;
                const auto to = right ? page_size : first;
                expected = actual = seed;
                std::memmove(expected.data() + to, expected.data() + from, n);
                detail::move_bytes(actual.data() + to, actual.data() + from, n);
                require(actual == expected, "overlapping block move");
            }
        }
}

void handoff() {
    constexpr u64 record = 0x102000;
    boot::Info good{};
    good.magic = boot::Info::signature;
    good.major = boot::Info::revision;
    good.bytes = sizeof(good);
    good.page_table = 0x100000;
    good.trampoline = 0x8000;
    good.rsdp = 0x101000;
    good.kernel = {0x200000, 0x100000};
    good.payload = {0x300000, 0x2000};
    good.root = {0x301000, page_size - 7};
    good.inventory = {0x103000, page_size};
    good.count = 2;
    std::array<boot::Range, 2> ranges{{{0x400000, 0x1000}, {0x500000, 0x1000}}};
    require(good.valid(record, ranges.data()), "valid XCBP");
    ++good.minor;
    require(good.valid(record, ranges.data()), "compatible minor");
    const auto reject = [&](auto mutate, const char *what) {
        auto candidate = good;
        mutate(candidate);
        require(!candidate.valid(record, ranges.data()), what);
    };
    reject([](auto &h) { h.magic ^= 1; }, "magic");
    reject([](auto &h) { --h.major; }, "major version");
    reject([](auto &h) { --h.bytes; }, "truncated header");
    reject([](auto &h) { h.count = 257; }, "truncated inventory");
    reject([](auto &h) { h.inventory.start = record; }, "mutable handoff");
    reject([](auto &h) { h.inventory.start = h.page_table; }, "inventory alias");
    reject([](auto &h) { h.kernel.size += page_size; }, "payload overlap");
    reject([](auto &h) { h.root.size = 0; }, "empty root");
    reject([](auto &h) { ++h.root.start; }, "unaligned root");
    reject([](auto &h) { h.root.start = h.payload.start - page_size; }, "root before payload");
    reject([](auto &h) { h.root.size = page_size + 1; }, "root past payload");
    reject([](auto &h) { h.root.size = ~u64{}; }, "wrapped root");
    reject([](auto &h) { h.trampoline = 0x100000; }, "SIPI address");
    reject([](auto &h) { h.page_table = boot::startup_limit; }, "AP root above 4 GiB");
    good.root = good.payload;
    require(good.valid(record, ranges.data()), "root can occupy the entire payload");
    const auto reject_range = [&](boot::Range range, const char *what) {
        auto copy = ranges;
        copy[0] = range;
        require(!good.valid(record, copy.data()), what);
    };
    reject_range(ranges[1], "overlapping memory");
    reject_range(good.kernel, "kernel alias");
    reject_range(good.payload, "allocator freed the boot payload");
    reject_range(good.inventory, "allocator freed the inventory");
    reject_range({record, page_size}, "allocator freed the header");
    reject_range({0x400000, ~u64{} - page_size + 1}, "range overflow");
    ranges[1] = {boot::physical_limit - page_size, page_size};
    require(good.valid(record, ranges.data()), "last direct page");
    ranges[1].size *= 2;
    require(!good.valid(record, ranges.data()), "memory past direct map");

    // Pad each descriptor, scramble the order and cross both old limits.
    constexpr usize stride = sizeof(efi::Descriptor) + 8, total = 641;
    std::array<boot::Range, total * stride / sizeof(boot::Range)> storage{};
    auto *map = reinterpret_cast<u8 *>(storage.data());
    for (usize i = 0; i < total; ++i) {
        const auto pa = boot::startup_limit + (i * 37 % total) * 2 * page_size;
        const efi::Descriptor descriptor{7, 0, pa, 0, 1, 0};
        std::memcpy(map + i * stride, &descriptor, sizeof(descriptor));
    }
    good.inventory.size = align_up(sizeof(storage));
    require(efi::normalize(storage.data(), sizeof(storage), stride, good.count) &&
                good.count == total && good.valid(record, storage.data()),
            "multi-page firmware inventory");
    for (usize i = 0; i < total; ++i)
        require(storage[i].start == boot::startup_limit + i * 2 * page_size &&
                    storage[i].size == page_size,
                "high range sorting");
    require(!efi::normalize(storage.data(), sizeof(storage) - 1, stride, good.count) &&
                !efi::normalize(storage.data(), sizeof(storage), 0, good.count),
            "descriptor truncation");
    const efi::Descriptor bad{7, 0, boot::physical_limit, 0, 1, 0};
    std::memcpy(map, &bad, sizeof(bad));
    require(!efi::normalize(storage.data(), stride, stride, good.count),
            "unaddressable firmware RAM");
}

void archive() {
    using boot::Archive;
    static_assert(Archive::payload_start(85) == page_size &&
                  Archive::payload_start(86) == 2 * page_size);
    for (unsigned count : {1u, 64u, 65u, 85u, 86u, 257u, 4097u}) {
        packing::Files files;
        for (unsigned i = count; i; --i)
            files.emplace("e" + std::to_string(99999 + i), packing::Buffer{});
        files.begin()->second = {1};
        files.rbegin()->second = {2, 3};
        auto data = packing::encode(files);
        auto view = [&] { return Archive::view({data.data(), data.size()}); };
        const auto index = view();
        require(index.valid() && index.count() == count, "archive directory");
        for (unsigned i = 0; i < count; ++i) {
            auto name = "e" + std::to_string(100000 + i);
            require(index.find(name.c_str()) == i && index.find(("/boot/" + name).c_str()) == i,
                    "archive name or path");
        }
        const auto last = index.file(count - 1);
        require(last.data && last.size == 2 && last.data[1] == 3, "archive extent");
        require(!index.entry(count).name && !index.file(~u32{}).data && index.find("e10000") < 0 &&
                    index.find("/boot/") < 0 && index.find("/other/e100000") < 0 &&
                    index.find(nullptr) < 0,
                "invalid archive lookup");
        if (count != 257)
            continue;
        require(!Archive::view({data.data(), data.size() - 1}).valid() &&
                    !Archive::view({data.data() + 1, page_size}).valid() &&
                    !Archive::view({nullptr, page_size}).valid() &&
                    !Archive::view(~u64{} - 7, page_size).valid(),
                "truncated, misaligned or wrapped extent");
        auto &header = *reinterpret_cast<Archive::Header *>(data.data());
        auto *entries = reinterpret_cast<boot::Entry *>(data.data() + sizeof(header));
        auto reject = [&](auto change, const char *what) {
            const auto old = header;
            const auto first = entries[0];
            const auto second = entries[1];
            change();
            require(!view().valid(), what);
            header = old;
            entries[0] = first;
            entries[1] = second;
        };
        reject([&] { header.magic ^= 1; }, "archive signature");
        reject([&] { header.count = ~u32{}; }, "truncated directory");
        reject([&] { entries[0].offset = page_size; }, "payload aliases directory");
        reject([&] { ++entries[0].offset; }, "unaligned payload");
        reject([&] { entries[0].size = ~u64{}; }, "payload overflow");
        reject([&] { entries[1].offset = entries[0].offset; }, "overlapping payloads");
        reject([&] { std::memcpy(entries[1].name, entries[0].name, sizeof(entries[0].name)); },
               "duplicate name");
        reject([&] { entries[0].name[0] = 'z'; }, "unsorted directory");
        reject([&] { entries[0].name[0] = '/'; }, "nested name");
        reject([&] { std::memset(entries[0].name, 'a', sizeof(entries[0].name)); },
               "unterminated name");
        entries[0].offset = ~u64{} - (page_size - 1);
        require(!index.entry(0).name && !index.file(0).data && index.find("e100000") < 0,
                "out-of-range payload returned through borrowed view");
    }
}

elf::Header header(u16 count, u64 entry) {
    elf::Header h{};
    std::memcpy(h.ident, "\177ELF\2\1\1", 7);
    h.type = elf::executable;
    h.machine = 62;
    h.version = 1;
    h.entry = entry;
    h.ehsize = h.phoff = sizeof(h);
    h.phentsize = sizeof(elf::Segment);
    h.phnum = count;
    return h;
}

void executable() {
    alignas(8) u8 buffer[2 * page_size]{};
    auto &h = *reinterpret_cast<elf::Header *>(buffer);
    h = header(1, page_size);
    auto &segment = *reinterpret_cast<elf::Segment *>(buffer + h.phoff);
    segment = {1, 5, page_size, page_size, 0, 16, page_size, page_size};
    elf::Image image;
    auto valid = [&] { return image.parse({buffer, sizeof(buffer)}, page_size, 0x10000); };
    require(valid(), "static executable");
    segment.flags = 7;
    require(!valid(), "writable code");
    segment.flags = 5;
    h.entry = 0x1000 + 16;
    require(!valid(), "entry in BSS");
    h.entry = 0x1000;
    segment.offset = ~u64{4095};
    require(!valid(), "file offset");
    segment.offset = page_size;
    h.phoff = ~u64{7};
    require(!valid(), "program header offset");
}

void root() {
    using elf::Segment;

    struct File {
        elf::Header h;
        Segment segments[3];
        u8 data[24];

        Bytes bytes() const { return {reinterpret_cast<const u8 *>(this), sizeof(*this)}; }
    };

    // LLD can put text and data partway into distinct pages and describe
    // a zero-initialized TLS template outside the load segments.
    constexpr auto offset = offsetof(File, data);
    constexpr auto text = page_size + offset, data = 2 * page_size + offset + 16;
    File good{};
    good.h = header(3, text + 7);
    good.segments[0] = {Segment::load, Segment::read | Segment::exec, offset, text, 0, 8, 16,
                        page_size};
    good.segments[1] = {
        Segment::load, Segment::read | Segment::write, offset + 16, data, 0, 8, page_size,
        page_size};
    good.segments[2] = {Segment::tls, Segment::read, offset, 4 * page_size, 0, 0, 8, 8};
    elf::Root image;
    require(image.parse(good.bytes()) && image.entry() == good.h.entry, "static root");
    unsigned count = 0;
    require(image.load([&](const Segment &s, const u8 *source) {
        const auto i = count++;
        return i < 2 && &s == &good.segments[i] && source == good.data + 16 * i;
    }) && count == 2,
            "root borrows only LOAD bytes");
    require(!image.load([](const auto &, const auto *) { return false; }), "root map failure");

    auto reject = [&](auto mutate, const char *what) {
        auto bad = good;
        mutate(bad);
        require(!image.parse(bad.bytes()), what);
    };
    reject([](auto &f) { f.h.type = elf::shared; }, "position-independent root");
    reject([](auto &f) { f.h.machine = 183; }, "wrong root architecture");
    reject([](auto &f) { f.h.phnum = 4; }, "truncated root program headers");
    reject([](auto &f) { ++f.h.entry; }, "root entry in zero fill");
    reject([](auto &f) { f.segments[2].type = Segment::interp; }, "interpreted root");
    reject([](auto &f) { f.segments[2].type = Segment::dynamic; }, "dynamic root");
    reject([](auto &f) { f.segments[0].flags |= Segment::write; }, "writable root code");
    reject([](auto &f) { f.segments[0].flags = Segment::exec; }, "unreadable root code");
    reject([](auto &f) { f.segments[1].vaddr -= page_size; }, "root LOADs sharing a page");
    reject([](auto &f) { ++f.segments[1].filesz; }, "root past exact file size");
    reject([](auto &f) { f.segments[1].memsz = 7; }, "root file larger than memory");
    reject([](auto &f) { ++f.segments[1].vaddr; }, "root alignment mismatch");
    reject([](auto &f) { f.segments[1].align = 3; }, "invalid root alignment");
    reject([](auto &f) { f.segments[1].memsz = ~u64{}; }, "wrapped root LOAD");
    reject(
        [](auto &f) {
            f.segments[0].vaddr -= page_size;
            f.h.entry -= page_size;
        },
        "root in the null page");
    reject([](auto &f) { f.segments[1].vaddr += 1ull << 47; }, "root outside user space");
}

void configuration() {
    auto parse = [](const char *text) {
        efi::Config config;
        return config.parse({reinterpret_cast<const u8 *>(text), std::strlen(text)});
    };
    require(parse("kernel=K\r\narchive=A\ninit=other"), "alternate init");
    require(!parse("kernel=K\narchive=A\n"), "missing init");
    require(!parse("kernel=K\narchive=A\ninit=one\ninit=two\n"), "duplicate init");

    efi::Config config;
    constexpr char command[] = "init=other";
    require(config.parse({reinterpret_cast<const u8 *>(command), sizeof(command) - 1}, true),
            "embedded configuration");
    const auto files = packing::encode({{"init", {1}}, {"other", {2, 3}}});
    const auto root = config.root({files.data(), files.size()});
    require(root.size == 2 && root.data == files.data() + 2 * page_size, "configured root extent");
    require(!config.root({files.data(), files.size() - 1}).size, "truncated boot payload");
    const auto missing = packing::encode({{"init", {1}}});
    require(!config.root({missing.data(), missing.size()}).size, "missing configured root");
}
} // namespace

int main() {
    bytes();
    block_copies();
    handoff();
    archive();
    executable();
    root();
    configuration();
    std::puts("boot contracts passed");
}
