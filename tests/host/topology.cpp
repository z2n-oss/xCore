#include "arch/x86_64/acpi.hpp"
#include "arch/x86_64/pci/layout.hpp"
#include "arch/x86_64/destination.hpp"
#include "vm/boot.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {
using namespace kernel::arch;
std::array<u8, Topology::broadcast> storage;
usize reserved;
bool denied;

void require(bool value, const char *what) {
    if (!value) {
        std::fprintf(stderr, "topology contract failed: %s\n", what);
        std::abort();
    }
}

struct Firmware {
    // Local APIC, flags and an I/O APIC covering ISA inputs.
    std::vector<u8> data{0, 0, 0xe0, 0xfe, 1, 0, 0, 0, 1, 12, 0, 0, 0, 0, 0xc0, 0xfe, 0, 0, 0, 0};

    void add(u32 id, bool extended, u32 flags = 1) {
        const auto start = data.size();
        data.resize(start + (extended ? 16 : 8));
        auto *p = data.data() + start;
        p[0] = extended ? 9 : 0;
        p[1] = extended ? 16 : 8;
        if (extended)
            std::memcpy(p + 4, &id, sizeof(id));
        else
            p[3] = u8(id);
        std::memcpy(p + (extended ? 8 : 4), &flags, sizeof(flags));
    }

    auto parse() const {
        reserved = 0;
        return decode_madt({data.data(), data.size()});
    }
};

void firmware() {
    Firmware map;
    map.add(255, true, 0);
    map.add(500, true, 2);
    require(!map.parse() && !reserved, "online-capable processors are not enabled");
    for (unsigned i = Topology::broadcast; i; --i)
        map.add(i - 1, i % 2);
    map.data.insert(map.data.end(), {2, 10, 0, 9, 20, 0, 0, 0, 15, 0, 99, 2});
    const auto parsed = map.parse();
    require(parsed && parsed->count == Topology::broadcast && reserved == parsed->count,
            "full physical destination namespace");
    for (unsigned i = 0; i < parsed->count; ++i)
        require(parsed->ids[i] == i, "missing or repeated physical processor");
    require(parsed->isa[9].pin == 20 && parsed->isa[9].flags == ((1u << 13) | (1u << 15)),
            "interrupt override");
    denied = true;
    require(!map.parse(), "identity allocation failure");
    denied = false;
    for (const auto id : {0u, 254u, 255u, 256u, ~u32{}}) {
        auto bad = map;
        bad.add(id, true);
        require(!bad.parse() && !reserved, "duplicate or unaddressable processor");
    }
    for (const auto &tail : std::vector<std::vector<u8>>{{9},
                                                         {9, 0},
                                                         {9, 8, 0, 0, 0, 0, 0, 0},
                                                         {1, 2},
                                                         {5, 12, 0},
                                                         {2, 10, 0, 9, 0, 0, 0, 0, 0, 0},
                                                         {2, 10, 0, 3, 0, 0, 0, 0, 2, 0}}) {
        auto bad = map;
        bad.data.insert(bad.data.end(), tail.begin(), tail.end());
        require(!bad.parse() && !reserved, "malformed firmware descriptor");
    }
}

void delivery(const Topology &topology, unsigned self, unsigned base, u64 targets) {
    std::array<unsigned, Topology::broadcast> arrivals{};
    unsigned writes = 0;
    const auto count = topology.count;
    const auto sent =
        xapic::notify(topology, self, targets, base, tlb_vector, [&](u32 id, u32 icr) {
            ++writes;
            require((icr & 255) == tlb_vector, "delivery vector");
            if (icr == ((3u << 18) | tlb_vector)) {
                for (unsigned i = 0; i < count; ++i)
                    arrivals[i] += i != self;
            } else if (icr == ((1u << 11) | tlb_vector)) {
                require(count <= 8 && id < 256, "unsupported flat destination");
                for (unsigned i = 0; i < count; ++i)
                    arrivals[i] += ((xapic::logical_id(i, count) >> 24) & id) != 0;
            } else {
                require(icr == tlb_vector && id < 255, "physical IPI encoding");
                for (unsigned i = 0; i < count; ++i)
                    arrivals[i] += topology.ids[i] == id;
            }
        });
    unsigned expected = 0;
    for (unsigned i = 0; i < count; ++i) {
        const bool addressed =
            i != self && i >= base && i - base < 64 && (targets & (u64{1} << (i - base)));
        require(arrivals[i] == unsigned(addressed), "IPI escaped or missed a CPU word");
        expected += addressed;
    }
    if (expected && (count <= 8 || (count <= 64 && expected == count - 1)))
        expected = 1;
    require(sent == writes && writes == expected, "ICR write accounting");
}

void routing() {
    // Nonidentity physical IDs make mixing up logical masks and APIC IDs visible.
    for (unsigned i = 0; i < storage.size(); ++i)
        storage[i] = u8(254 - i);
    for (unsigned count = 1; count <= 8; ++count) {
        Topology topology{storage.data(), count};
        for (unsigned self = 0; self < count; ++self)
            for (unsigned mask = 0; mask < (1u << count); ++mask)
                delivery(topology, self, 0, mask);
    }
    for (unsigned count : {9u, 31u, 32u, 63u, 64u, 65u, 127u, 128u, 129u, 193u, 255u}) {
        Topology topology{storage.data(), count};
        for (unsigned self : {0u, count / 2, count - 1}) {
            require(!xapic::logical_id(self, count), "duplicate logical destination");
            for (unsigned base = 0; base < count; base += 64) {
                const auto valid = ~u64{} >> (64 - xc::min(64, count - base));
                delivery(topology, self, base, valid);
                delivery(topology, self, base, valid & 0x5555555555555555ull);
                for (u64 bits = valid; bits; bits &= bits - 1)
                    delivery(topology, self, base, bits & -bits);
            }
        }
    }
    Topology topology{storage.data(), 65};
    const auto reject = [&](unsigned self, unsigned base, u64 targets) {
        try {
            xapic::notify(topology, self, targets, base, wake_vector,
                          [](u32, u32) { require(false, "emitted an invalid IPI"); });
        } catch (const std::runtime_error &) {
            return;
        }
        require(false, "accepted an invalid CPU word");
    };
    reject(0, 64, 2);
    reject(0, 1, 1);
    reject(0, 128, 1);
    reject(65, 0, 1);
}

void registers() {
    alignas(8) u8 bytes[256]{};
    const pci::Registers config{bytes};
    bytes[6] = 1u << 4;
    bytes[0x34] = 0x40;
    bytes[0x40] = 0x10;
    bytes[0x41] = 0xc0;
    bytes[0xc0] = 0x11;
    auto caps = pci::Capabilities::read(config);
    require(caps.express == 0x40 && caps.msix == 0xc0, "capability discovery");
    for (auto next : {1, 0x40, 0x41, 0xc0, 0xff}) {
        bytes[0xc1] = u8(next);
        require(!pci::Capabilities::read(config).express, "invalid capability chain");
    }
    bytes[0xc1] = 0xd0;
    bytes[0xd0] = 0x11;
    require(!pci::Capabilities::read(config).msix, "ambiguous MSI-X capability");

    for (const auto start : {0x40, 0x44}) {
        bytes[0x34] = start;
        bytes[0x41] = start == 0x40 ? 0x44 : 0;
        bytes[0x44] = 0x11;
        bytes[0x45] = start == 0x44 ? 0x40 : 0;
        require(!pci::Capabilities::read(config).express, "overlapping capability bodies");
    }
    pci::Layout layout;
    layout.bars[4] = {1ull << 44, 16384};
    layout.table = pci::Window::decode(4, 48);
    layout.pending = pci::Window::decode(0x804, 8);
    require(layout.valid() && layout.permits(4, 48, 8) && layout.permits(4, 16383, 1),
            "64-bit BAR");
    require(!layout.permits(4, 40, 8) && !layout.permits(4, 0x804, 4) &&
                !layout.permits(4, 49, 4) && !layout.permits(4, 100, 0) &&
                !layout.permits(4, 16384, 1) && !layout.permits(4, ~7ull, 8) &&
                !layout.permits(0x100000004, 48, 1) && !layout.permits(2, 0, 1),
            "kernel-only MSI-X and checked register extents");
    layout.table.offset = 0x7f0;
    require(!layout.valid(), "MSI-X table overlaps pending bits");
    layout.pending.bar = 7;
    require(!layout.valid(), "invalid pending BAR");
}

void isolation() {
    u8 config[24]{};
    config[11] = 0xe0;
    config[19] = 0xff;
    u8 table[] = {47,   1,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    0, 0, 32, 0, 0, 0, 0, 0, 0,  0,
                  0xd9, 0xfe, 0, 0, 0, 0, 3, 8, 0, 0, 2, 0xff, 0, 0, 1,  8, 0, 0, 0, 0, 31, 7};
    const auto decode = [&] {
        return decode_remapper({config, sizeof(config)}, {table, sizeof(table)}, 2);
    };
    require(!decode().covers(255), "a root endpoint gives no downstream authority");
    table[36] = 2;
    auto unit = decode();
    require(unit.registers == 0xfed90000 && unit.ecam == 0xe0000000 && unit.host_width == 48 &&
                unit.ioapic_source == 0xff00 && unit.covers(255) && !unit.covers(0),
            "explicit requester coverage");
    for (unsigned bytes = 0; bytes < sizeof(table); ++bytes)
        require(!decode_remapper({config, sizeof(config)}, {table, bytes}, 2).registers,
                "truncated remapping unit");
    for (unsigned index : {0u, 1u, 12u, 18u, 20u, 28u, 29u, 32u, 37u, 41u, 42u, 43u}) {
        const auto before = table[index];
        table[index] = 0xff;
        if (index == 1)
            table[index] = 0;
        require(!decode().registers, "unverified DMA domain");
        table[index] = before;
    }
    table[16] = 1;
    require(!decode().registers, "mixed include-all and PCI scopes");
    table[14] = 24;
    const auto all = [&] { return decode_remapper({config, sizeof(config)}, {table, 36}, 2); };
    require(all().covers(0), "all functions under one remapper");
    table[33] = 0;
    require(!all().registers, "I/O APIC source aliases a device");
    table[33] = 0xff;
    config[18] = 1;
    require(!all().registers, "missing root bus");
}
} // namespace

namespace kernel {
[[noreturn]] void panic(const char *message) {
    throw std::runtime_error(message);
}

void *vm::boot_storage(xc::usize bytes) {
    reserved = bytes;
    return denied || bytes > storage.size() ? nullptr : storage.data();
}
} // namespace kernel

int main() {
    firmware();
    isolation();
    registers();
    routing();
    std::puts("ACPI and xAPIC destination contracts passed");
}
