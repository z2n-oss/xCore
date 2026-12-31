#include <xc/boot/protocol.hpp>
#include <xc/detail/bytes.hpp>
#include <xc/boot/archive.hpp>
#include <xc/elf/format.hpp>
#include "config.hpp"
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

void handoff() {
    boot::Info good{};
    good.magic = boot::Info::signature;
    good.major = boot::Info::revision;
    good.bytes = sizeof(good);
    good.page_table = 0x100000;
    good.trampoline = 0x8000;
    good.rsdp = 0x101000;
    good.kernel = {0x200000, 0x100000};
    good.archive = {0x300000, 0x2000};
    std::memcpy(good.init, "init", 5);
    good.count = 2;
    good.usable[0] = {0x400000, 0x1000};
    good.usable[1] = {0x500000, 0x1000};
    require(good.valid(), "valid XCBP");
    ++good.minor;
    require(good.valid(), "compatible minor");
    const auto reject = [&](auto mutate, const char *what) {
        auto candidate = good;
        mutate(candidate);
        require(!candidate.valid(), what);
    };
    reject([](auto &h) { h.magic ^= 1; }, "magic");
    reject([](auto &h) { ++h.major; }, "major version");
    reject([](auto &h) { h.bytes = 112; }, "truncated range list");
    reject([](auto &h) { h.count = 241; }, "range count");
    reject([](auto &h) { h.usable[1] = h.usable[0]; }, "overlapping memory");
    reject([](auto &h) { h.usable[0] = h.kernel; }, "kernel alias");
    reject([](auto &h) { h.archive = h.kernel; }, "module overlap");
    reject([](auto &h) { h.trampoline = 0x100000; }, "SIPI address");
    reject([](auto &h) { h.usable[0].size = -4096ull; }, "range overflow");
    reject([](auto &h) { h.init[31] = 'x'; }, "unterminated init");
}

void archive() {
    boot::Archive a{};
    a.magic = boot::Archive::signature;
    a.entries[0] = {"init", page_size, 32};
    a.count = 1;
    require(a.valid(2 * page_size), "archive");
    require(!a.valid(page_size + 31), "partial entry");
    a.entries[1] = a.entries[0];
    a.count = 2;
    require(!a.valid(2 * page_size), "overlapping entries");
    a.count = 1;
    a.entries[0].size = ~u64{0};
    require(!a.valid(2 * page_size), "entry overflow");
}

void executable() {
    alignas(8) u8 buffer[2 * page_size]{};
    auto &h = *reinterpret_cast<elf::Header *>(buffer);
    std::memcpy(h.ident, "\177ELF\2\1\1", 7);
    h.type = 2;
    h.machine = 62;
    h.version = 1;
    h.entry = page_size;
    h.ehsize = h.phoff = sizeof(h);
    h.phentsize = sizeof(elf::Segment);
    h.phnum = 1;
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

void configuration() {
    auto parse = [](const char *text) {
        efi::Config config;
        return config.parse({reinterpret_cast<const u8 *>(text), std::strlen(text)});
    };
    require(parse("kernel=K\r\narchive=A\ninit=other"), "alternate init");
    require(!parse("kernel=K\narchive=A\n"), "missing init");
    require(!parse("kernel=K\narchive=A\ninit=one\ninit=two\n"), "duplicate init");
}
} // namespace

int main() {
    bytes();
    handoff();
    archive();
    executable();
    configuration();
    std::puts("boot contracts passed");
}
