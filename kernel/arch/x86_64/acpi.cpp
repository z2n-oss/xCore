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

const Table *checked_table(u64 pa) {
    const auto *t = reinterpret_cast<const Table *>(physical(pa, sizeof(Table)));
    if (t->length < sizeof(Table) || t->length > (1u << 20) ||
        t->length > boot::startup_limit - pa ||
        !checksum(reinterpret_cast<const u8 *>(t), t->length))
        return {};
    return t;
}

const Table *table(u64 pa) {
    if (auto *t = checked_table(pa))
        return t;
    panic("invalid ACPI table");
}

Bytes optional_table(u64 pa) {
    if (auto *t = checked_table(pa))
        return {reinterpret_cast<const u8 *>(t + 1), t->length - sizeof(Table)};
    return {};
}

const Table *madt(u64 pa, Bytes &mcfg, Bytes &dmar) {
    auto *root = reinterpret_cast<const Root *>(physical(pa, sizeof(Root)));
    if (memcmp(root->signature, "RSD PTR ", 8) || root->revision < 2 ||
        root->length < sizeof(Root) || root->length > page_size ||
        !checksum(physical(pa, 20), 20) || !checksum(physical(pa, root->length), root->length))
        panic("invalid ACPI root");
    auto *xsdt = table(root->xsdt);
    if (memcmp(xsdt->signature, "XSDT", 4) || (xsdt->length - sizeof(Table)) % 8)
        panic("missing XSDT");
    auto *entries = reinterpret_cast<const u8 *>(xsdt + 1);
    const Table *interrupts = nullptr;
    unsigned configs = 0, units = 0;
    for (usize i = 0; i + 8 <= xsdt->length - sizeof(Table); i += 8) {
        auto address = read<u64>(entries + i);
        const auto *signature = physical(address, sizeof(Table));
        if (!memcmp(signature, "APIC", 4))
            interrupts = table(address);
        if (!memcmp(signature, "MCFG", 4))
            mcfg = ++configs == 1 ? optional_table(address) : Bytes{};
        if (!memcmp(signature, "DMAR", 4))
            dmar = ++units == 1 ? optional_table(address) : Bytes{};
    }
    if (!interrupts)
        panic("missing MADT");
    return interrupts;
}
} // namespace

Remapper decode_remapper(Bytes mcfg, Bytes dmar, u8 ioapic_id) {
    Remapper result;
    if (!mcfg.data || !dmar.data || mcfg.size != 24 || read<u16>(mcfg.data + 16) || mcfg.data[18] ||
        !dmar.contains(0, 28))
        return {};
    result.ecam = read<u64>(mcfg.data + 8);
    result.last_bus = mcfg.data[19];
    // Require interrupt remapping, one segment-zero DRHD and no reserved
    // mappings or other unhandled DMA-remapping structures.
    const auto *unit = dmar.data + 12;
    result.host_width = dmar.data[0] + 1;
    if (!(dmar.data[1] & 1) || result.host_width < 32 || result.host_width > 52 ||
        read<u16>(unit) || read<u16>(unit + 2) != dmar.size - 12 || read<u16>(unit + 6) ||
        (unit[4] & ~1) || unit[5])
        return {};
    result.registers = read<u64>(unit + 8);
    const u64 limit = u64{1} << result.host_width;
    const boot::Range regs{result.registers, page_size};
    const boot::Range config{result.ecam, (u64(result.last_bus) + 1) << 20};
    if (!regs.valid(limit) || !config.valid(limit) || result.ecam % (1ull << 20) ||
        regs.overlaps(config))
        return {};

    bool controller = false;
    u64 listed[4]{};
    for (usize pos = 28; pos < dmar.size; pos += 8) {
        const auto *scope = dmar.data + pos;
        if (!dmar.contains(pos, 8) || scope[1] != 8 || scope[6] >= 32 || scope[7] >= 8)
            return {};
        const u8 function = (scope[6] << 3) | scope[7];
        if (scope[0] == 3) {
            if (controller || scope[4] != ioapic_id)
                return {};
            controller = true;
            result.ioapic_source = (u16(scope[5]) << 8) | function;
        } else {
            const auto bit = u64{1} << (function % 64);
            auto &word = listed[function / 64];
            if ((scope[0] != 1 && scope[0] != 2) || scope[5] || (unit[4] & 1) || (word & bit))
                return {};
            word |= bit;
            if (scope[0] == 2)
                result.ports[function / 64] |= bit;
        }
    }
    if (!controller)
        return {};
    if (unit[4] & 1)
        for (auto &word : result.ports)
            word = ~u64{};
    // An assignable endpoint must never share the I/O APIC source ID.
    if (result.ioapic_source < 256 && result.covers(u8(result.ioapic_source)))
        return {};
    return result;
}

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
                topology.ioapic_id = record[2];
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
    Bytes mcfg{}, dmar{};
    const auto *table = madt(rsdp, mcfg, dmar);
    auto topology =
        decode_madt({reinterpret_cast<const u8 *>(table + 1), table->length - sizeof(Table)});
    if (!topology)
        panic(topology.error());
    const auto unit = decode_remapper(mcfg, dmar, topology->ioapic_id);
    const auto distinct = [&](u64 address) {
        const boot::Range regs{address, page_size};
        return !regs.overlaps({unit.registers, page_size}) &&
               !regs.overlaps({unit.ecam, (u64(unit.last_bus) + 1) << 20});
    };
    if (unit.registers && distinct(topology->ioapic) && distinct(topology->lapic))
        topology->remapper = unit;
    return *topology;
}
} // namespace kernel::arch
