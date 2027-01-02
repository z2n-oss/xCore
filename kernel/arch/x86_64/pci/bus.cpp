#include "bus.hpp"
#include "layout.hpp"
#include "remap.hpp"
#include "../acpi.hpp"
#include "diag/print.hpp"
#include "vm/boot.hpp"
#include <xc/clock.hpp>
#include <new>

namespace kernel::arch::pci {
struct Function {
    u32 identity{};
    u16 source{};
    Registers config;
    Capabilities caps;
    Layout layout;
    Registers bars[bar_count];
    u32 saved[bar_count]{};
    Domain domain;
    u64 reset_start{};
    bool failed{};

    Registers vectors() const {
        const auto &table = layout.table;
        return bars[table.bar].at(table.offset);
    }

    void mask_all(bool enabled) const {
        const u16 control = (1 << 14) | (enabled ? 1 << 15 : 0);
        config.write<u16>(caps.msix + 2, control);
    }

    void command(u16 flags) const {
        config.write<u16>(4, (1u << 10) | flags); // Never use legacy INTx.
    }
};

namespace {
Function *functions;
unsigned count;
constexpr u16 decode = 2, master = 4;

bool routed(Registers bridge, boot::Range bar, bool prefetch) {
    const unsigned at = prefetch ? 0x24 : 0x20;
    auto base = bridge.read<u16>(at), end = bridge.read<u16>(at + 2);
    if ((base & 15) != (end & 15) || (base & 15) > unsigned(prefetch))
        return false;
    u64 first = u64(base & 0xfff0) << 16;
    u64 last = (u64(end & 0xfff0) << 16) | 0xfffff;
    if (prefetch && (base & end & 1)) {
        first |= u64(bridge.read<u32>(0x28)) << 32;
        last |= u64(bridge.read<u32>(0x2c)) << 32;
    }
    return bar.start >= first && bar.start + bar.size - 1 <= last;
}

bool usable(const Function &candidate, const Topology &topology, boot::Range bar) {
    const auto &unit = topology.remapper;
    if (!bar.valid(u64{1} << unit.host_width) || (bar.size & (bar.size - 1)) ||
        bar.start % bar.size || bar.overlaps({unit.registers, page_size}) ||
        bar.overlaps({unit.ecam, (u64(unit.last_bus) + 1) << 20}) ||
        bar.overlaps({topology.ioapic, page_size}) || bar.overlaps({topology.lapic, page_size}))
        return false;
    for (unsigned i = 0; i <= count; ++i) {
        const auto &prior = i < count ? functions[i] : candidate;
        for (auto assigned : prior.layout.bars)
            if (assigned.size && assigned.overlaps(bar))
                return false;
    }
    return true;
}

// Probe only endpoints behind dedicated root ports. Memory decoding and
// bus mastering stay off for the complete 32- or 64-bit size transaction.
bool measure(Function &fn, Registers bridge, const Topology &topology) {
    const auto config = fn.config;
    for (unsigned i = 0; i < bar_count; ++i)
        fn.saved[i] = config.read<u32>(0x10 + 4 * i);
    for (unsigned i = 0; i < bar_count; ++i) {
        const unsigned reg = 0x10 + 4 * i;
        const u32 flags = fn.saved[i] & 15;
        const bool wide = flags & 4;
        if ((flags & 3) || (wide && i + 1 == bar_count))
            return false;
        config.write<u32>(reg, ~0u);
        if (wide)
            config.write<u32>(reg + 4, ~0u);
        u64 base = fn.saved[i] & ~15u;
        u64 mask = config.read<u32>(reg) & ~15u;
        if (wide) {
            base |= u64(fn.saved[i + 1]) << 32;
            mask |= u64(config.read<u32>(reg + 4)) << 32;
            config.write<u32>(reg + 4, fn.saved[i + 1]);
        }
        config.write<u32>(reg, fn.saved[i]);
        if (!wide && !mask && !base)
            continue;
        const boot::Range bar{base, wide ? -mask : u32(-mask)};
        if (!usable(fn, topology, bar) || !routed(bridge, bar, flags & 8))
            return false;
        fn.layout.bars[i] = bar;
        if (wide)
            ++i;
    }

    const auto msix = fn.caps.msix;
    const unsigned entries = (config.read<u16>(msix + 2) & 0x7ff) + 1;
    fn.layout.table = Window::decode(config.read<u32>(msix + 4), entries * 16);
    fn.layout.pending = Window::decode(config.read<u32>(msix + 8), ((entries + 63) / 64) * 8);
    return fn.layout.valid();
}

// Only a non-multifunction PCIe endpoint at 00.0 on a private bus is
// eligible. The assigned bus doubles as its nonzero VT-d domain ID.
bool inspect(Function &fn, const boot::Info &info, const Topology &topology, Registers bridge) {
    const auto &unit = topology.remapper;
    const auto port = Capabilities::read(bridge).express;
    const u8 bus = bridge.read<u8>(0x19);
    const u16 command = bridge.read<u16>(4);
    if (!(command & decode) || !port || ((bridge.read<u16>(port + 2) >> 4) & 15) != 4 ||
        bridge.read<u8>(0x18) || !bus || bus > unit.last_bus || bus != bridge.read<u8>(0x1a) ||
        bus == (unit.ioapic_source >> 8))
        return false;
    fn.source = u16(bus) << 8;
    for (unsigned i = 0; i < count; ++i)
        if (functions[i].source == fn.source)
            return false;
    fn.config = Registers{vm::map_mmio(info, {unit.ecam + (u64(bus) << 20), page_size})};
    const auto config = fn.config;
    if (!config || config.read<u16>(0) == 0xffff || config.read<u8>(0x0e))
        return false;
    fn.identity = config.read<u32>(0);
    fn.caps = Capabilities::read(config);
    const auto express = fn.caps.express;
    if (!express || !fn.caps.msix || (config.read<u16>(express + 2) & 0xf0) ||
        !(config.read<u32>(express + 4) & (1u << 28)))
        return false;
    fn.mask_all(false);
    fn.command(0);
    if ((config.read<u16>(4) & 7) || !measure(fn, bridge, topology))
        return false;
    for (unsigned i = 0; i < bar_count; ++i) {
        const auto bar = fn.layout.bars[i];
        if (!bar.size)
            continue;
        fn.bars[i] = Registers{vm::map_mmio(info, bar)};
        if (!fn.bars[i])
            return false;
    }
    // Firmware may quiesce the boot device's upstream bridge at exit.
    // Restore forwarding only after validating this private bus under
    // VT-d. Endpoint DMA stays off until the driver attaches a domain.
    if (!(command & master)) {
        bridge.write<u16>(4, command | master);
        if (bridge.read<u16>(4) != (command | master))
            return false;
    }
    return true;
}
} // namespace

void discover(const boot::Info &info, const Topology &topology) {
    const auto &unit = topology.remapper;
    Registers bus{vm::map_mmio(info, {unit.ecam, 1ull << 20})};
    if (!bus)
        return;
    u8 ports[256];
    unsigned total = 0;
    for (unsigned i = 0; i < 256; ++i) {
        if (!unit.covers(u8(i)))
            continue;
        const auto config = bus.at(i * page_size);
        if (config.read<u16>(0) != 0xffff && (config.read<u8>(0x0e) & 0x7f) == 1 &&
            config.read<u16>(0x0a) == 0x0604)
            ports[total++] = u8(i);
    }
    functions = static_cast<Function *>(vm::boot_storage(total * sizeof(Function)));
    if (!functions)
        return;
    for (unsigned i = 0; i < total; ++i) {
        auto &fn = *new (functions + count) Function{};
        if (inspect(fn, info, topology, bus.at(ports[i] * page_size))) {
            ++count;
            XC_LOG(Info, debugcon, "xCore: isolated PCIe function={:#x} identity={:#x}", fn.source,
                   fn.identity);
        }
    }
}

Result<Function *> select(u32 identity) {
    Function *found = nullptr;
    for (unsigned i = 0; i < count; ++i)
        if (functions[i].identity == identity) {
            if (found)
                return std::unexpected(Status::conflict);
            found = functions + i;
        }
    if (!found)
        return std::unexpected(Status::missing);
    return found;
}

Status enable(Function &fn, unsigned line, u64 &remaining_ns) {
    if (fn.failed)
        return Status::unavailable;
    // A new driver can sleep through the remainder of the PCIe reset
    // interval without holding a kernel lock or stalling a processor.
    if (fn.reset_start) {
        const auto elapsed =
            monotonic::convert(monotonic::counter() - fn.reset_start, counter_scale());
        if (elapsed < 100 * monotonic::ms) {
            remaining_ns = 100 * monotonic::ms - elapsed;
            return Status::busy;
        }
        if (fn.config.read<u32>(0) != fn.identity)
            return Status::unavailable;
        fn.reset_start = 0;
    }
    fn.command(0);
    for (unsigned i = 0; i < bar_count; ++i)
        fn.config.write<u32>(0x10 + 4 * i, fn.saved[i]);
    for (unsigned i = 0; i < bar_count; ++i)
        if (fn.saved[i] != fn.config.read<u32>(0x10 + 4 * i))
            return Status::unavailable;
    fn.command(decode);
    if ((fn.config.read<u16>(4) & 7) != decode) {
        fn.command(0);
        return Status::unavailable;
    }
    fn.mask_all(true);
    const auto table = fn.vectors();
    for (usize pos = 12; pos < fn.layout.table.bytes; pos += 16)
        table.write<u32>(pos, 1);
    // Remappable MSI, no subhandle. The kernel owns every MSI-X entry.
    table.write<u32>(0, 0xfee00010u | (line << 5));
    table.write<u32>(4, 0);
    table.write<u32>(8, 0);
    fn.config.write<u16>(fn.caps.msix + 2, 1 << 15);
    if ((fn.config.read<u16>(fn.caps.msix + 2) & (3 << 14)) != (1 << 15)) {
        fn.command(0);
        return Status::unavailable;
    }
    return Status::ok;
}

void reset(Function &fn, unsigned line) {
    fn.mask_all(false);
    fn.command(decode);
    const bool stopped = !(fn.config.read<u16>(4) & master);
    fn.command(0);
    fn.config.write<u16>(fn.caps.express + 8, 1u << 15); // Function Level Reset
    fn.reset_start = monotonic::counter();
    if (!detach(fn.domain, fn.source, line, stopped)) {
        fn.failed = true;
        XC_LOG(Error, debugcon, "xCore: quarantined PCIe function {:#x}", fn.source);
    }
}

void route(Function &fn, bool enabled) {
    fn.vectors().write<u32>(12, enabled ? 0 : 1);
}

Result<u64> map(Function &fn, unsigned line, vm::Region &memory) {
    auto status = attach(fn.domain, fn.source, line, memory);
    if (status != Status::ok)
        return std::unexpected(status);
    fn.command(decode | master);
    if (!(fn.config.read<u16>(4) & master)) {
        if (!detach(fn.domain, fn.source, line, true))
            fn.failed = true;
        return std::unexpected(Status::unavailable);
    }
    return first_iova;
}

Result<u32> config(Function &fn, u64 offset, u64 width) {
    if (width > 4 || !Layout::aligned(offset, width) || offset >= 256)
        return std::unexpected(Status::invalid);
    if (width == 4)
        return fn.config.read<u32>(offset);
    if (width == 2)
        return fn.config.read<u16>(offset);
    return fn.config.read<u8>(offset);
}

Result<u64> access(Function &fn, u64 bar, u64 offset, u64 width, bool write, u64 value) {
    if (!fn.layout.permits(bar, offset, width))
        return std::unexpected(Status::denied);
    const auto regs = fn.bars[bar];
    const auto op = [&]<class T>() -> u64 {
        if (!write)
            return regs.read<T>(offset);
        regs.write<T>(offset, T(value));
        return 0;
    };
    switch (width) {
    case 1:
        return op.template operator()<u8>();
    case 2:
        return op.template operator()<u16>();
    case 4:
        return op.template operator()<u32>();
    default:
        return op.template operator()<u64>();
    }
}
} // namespace kernel::arch::pci
