#include "acpi.hpp"
#include <xc/memory.hpp>
#include "log.hpp"

namespace kernel::arch {
namespace {
struct [[gnu::packed]] Root {
    char signature[8];
    u8 checksum, oem[6], revision;
    u32 rsdt, length;
    u64 xsdt;
    u8 ext_sum, reserved[3];
};

struct [[gnu::packed]] Table {
    char signature[4];
    u32 length;
    u8 rest[28];
};

const u8 *physical(u64 pa, usize bytes) {
    if (!pa || pa >= boot::physical_limit || bytes > boot::physical_limit - pa)
        panic("ACPI table outside direct map");
    return reinterpret_cast<const u8 *>(boot::direct_base + pa);
}

bool checksum(const u8 *data, usize bytes) {
    u8 sum = 0;
    for (usize i = 0; i < bytes; ++i)
        sum += data[i];
    return sum == 0;
}

template <class T> T read(const u8 *address) {
    T value;
    memcpy(&value, address, sizeof(T));
    return value;
}

const Table *table(u64 pa) {
    auto *t = reinterpret_cast<const Table *>(physical(pa, sizeof(Table)));
    if (t->length < sizeof(Table) || t->length > (1u << 20) ||
        !checksum(physical(pa, t->length), t->length))
        panic("invalid ACPI table");
    return t;
}

const Table *madt(u64 pa) {
    auto *root = reinterpret_cast<const Root *>(physical(pa, sizeof(Root)));
    if (memcmp(root->signature, "RSD PTR ", 8) || root->revision < 2 ||
        root->length < sizeof(Root) || root->length > page_size ||
        !checksum(physical(pa, root->length), root->length))
        panic("invalid ACPI root");
    auto *xsdt = table(root->xsdt);
    if (memcmp(xsdt->signature, "XSDT", 4))
        panic("missing XSDT");
    auto *entries = reinterpret_cast<const u8 *>(xsdt + 1);
    for (usize i = 0; i + 8 <= xsdt->length - sizeof(Table); i += 8) {
        auto address = read<u64>(entries + i);
        if (!memcmp(physical(address, sizeof(Table)), "APIC", 4))
            return table(address);
    }
    panic("missing MADT");
}
} // namespace

Topology discover(u64 rsdp) {
    auto *t = madt(rsdp);
    if (t->length < 44)
        panic("truncated MADT");
    auto *bytes = reinterpret_cast<const u8 *>(t);
    Topology topology;
    for (unsigned i = 0; i < irq_count; ++i)
        topology.isa[i].pin = i;
    topology.lapic = read<u32>(bytes + 36);
    auto add = [&](u32 id, u32 flags) {
        if (!(flags & 1))
            return;
        if (id >= 255 || topology.count == max_cpus)
            panic("unsupported CPU topology");
        for (unsigned i = 0; i < topology.count; ++i)
            if (topology.ids[i] == id)
                panic("duplicate APIC ID");
        topology.ids[topology.count++] = id;
    };
    for (usize pos = 44; pos < t->length;) {
        const auto *record = bytes + pos;
        if (pos + 2 > t->length || record[1] < 2 || record[1] > t->length - pos)
            panic("truncated APIC record");
        const auto size = record[1];
        switch (record[0]) {
        case 0:
            if (size >= 8)
                add(record[3], read<u32>(record + 4));
            break;
        case 1:
            if (size >= 12 && read<u32>(record + 8) == 0)
                topology.ioapic = read<u32>(record + 4);
            break;
        case 2:
            if (size >= 10 && record[2] == 0 && record[3] < irq_count) {
                auto &route = topology.isa[record[3]];
                route.pin = read<u32>(record + 4);
                u16 flags = read<u16>(record + 8);
                if ((flags & 3) == 3)
                    route.flags |= 1u << 13;
                if ((flags & 12) == 12)
                    route.flags |= 1u << 15;
            }
            break;
        case 5:
            if (size >= 12)
                topology.lapic = read<u64>(record + 4);
            break;
        case 9:
            if (size >= 16)
                add(read<u32>(record + 4), read<u32>(record + 8));
            break;
        }
        pos += size;
    }
    if (!topology.count || !topology.ioapic || !topology.lapic || topology.ioapic % page_size ||
        topology.lapic % page_size || topology.lapic >= boot::physical_limit)
        panic("unsupported APIC configuration");
    return topology;
}
} // namespace kernel::arch
