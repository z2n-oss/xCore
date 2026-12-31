#include "acpi.hpp"
#include <xc/memory.hpp>
#include "log.hpp"
#include "vm/boot.hpp"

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
    if (!pa || pa >= boot::startup_limit || bytes > boot::startup_limit - pa)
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
        !checksum(physical(pa, 20), 20) || !checksum(physical(pa, root->length), root->length))
        panic("invalid ACPI root");
    auto *xsdt = table(root->xsdt);
    if (memcmp(xsdt->signature, "XSDT", 4) || (xsdt->length - sizeof(Table)) % 8)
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

std::expected<Topology, const char *> decode_madt(Bytes payload) {
    if (!payload.data || payload.size < 8)
        return std::unexpected("truncated MADT");
    Topology topology;
    for (unsigned i = 0; i < irq_count; ++i)
        topology.isa[i].pin = i;
    topology.lapic = read<u32>(payload.data);

    // A transient bitmap represents the hardware's eight-bit destination
    // field. Only the discovered IDs need permanent storage.
    u64 seen[(Topology::broadcast + 1) / 64]{};
    unsigned overridden = 0;
    bool relocated = false;
    for (usize pos = 8; pos < payload.size;) {
        const auto *record = payload.data + pos;
        if (!payload.contains(pos, 2) || record[1] < 2 || !payload.contains(pos, record[1]))
            return std::unexpected("truncated APIC record");
        const auto size = record[1];
        switch (record[0]) {
        case 0:
        case 9: {
            const bool extended = record[0] == 9;
            if (size < (extended ? 16 : 8))
                return std::unexpected("truncated processor entry");
            if (!(read<u32>(record + (extended ? 8 : 4)) & 1))
                break;
            const u32 id = extended ? read<u32>(record + 4) : record[3];
            if (id >= Topology::broadcast)
                return std::unexpected("processor requires x2APIC");
            auto &word = seen[id / 64];
            const u64 bit = u64{1} << (id % 64);
            if (word & bit)
                return std::unexpected("duplicate APIC ID");
            word |= bit;
            ++topology.count;
            break;
        }
        case 1:
            if (size < 12)
                return std::unexpected("truncated I/O APIC entry");
            if (read<u32>(record + 8) == 0) {
                if (topology.ioapic)
                    return std::unexpected("ambiguous ISA I/O APIC");
                topology.ioapic = read<u32>(record + 4);
            }
            break;
        case 2:
            if (size < 10)
                return std::unexpected("truncated interrupt override");
            if (record[2] == 0 && record[3] < irq_count) {
                const auto line = record[3];
                if (overridden & (1u << line))
                    return std::unexpected("duplicate ISA interrupt override");
                overridden |= 1u << line;
                auto &route = topology.isa[line];
                route.pin = read<u32>(record + 4);
                const u16 flags = read<u16>(record + 8);
                if ((flags & 3) == 2 || (flags & 12) == 8)
                    return std::unexpected("invalid ISA interrupt flags");
                if ((flags & 3) == 3)
                    route.flags |= 1u << 13;
                if ((flags & 12) == 12)
                    route.flags |= 1u << 15;
            }
            break;
        case 5:
            if (size < 12)
                return std::unexpected("truncated local APIC override");
            if (relocated)
                return std::unexpected("duplicate local APIC override");
            relocated = true;
            topology.lapic = read<u64>(record + 4);
            break;
        }
        pos += size;
    }
    if (!topology.count || !topology.ioapic || !topology.lapic || topology.ioapic % page_size ||
        topology.lapic % page_size || topology.lapic >= boot::startup_limit ||
        topology.lapic == topology.ioapic)
        return std::unexpected("unsupported APIC configuration");

    topology.ids = static_cast<u8 *>(vm::boot_storage(topology.count));
    if (!topology.ids)
        return std::unexpected("no memory for CPU identities");
    unsigned index = 0, base = 0;
    for (auto word : seen) {
        for (; word; word &= word - 1)
            topology.ids[index++] = u8(base + __builtin_ctzll(word));
        base += 64;
    }
    return topology;
}

Topology discover(u64 rsdp) {
    const auto *table = madt(rsdp);
    auto topology =
        decode_madt({reinterpret_cast<const u8 *>(table + 1), table->length - sizeof(Table)});
    if (!topology)
        panic(topology.error());
    return *topology;
}
} // namespace kernel::arch
