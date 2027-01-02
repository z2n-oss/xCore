#include "remap.hpp"
#include "registers.hpp"
#include "../acpi.hpp"
#include "diag/print.hpp"
#include "sync.hpp"
#include "vm/vm.hpp"
#include <cpuid.h>
#include <xc/clock.hpp>

namespace kernel::arch::pci {
namespace {
// VT-d legacy translation, 128-bit queued invalidations and xAPIC IRTEs.
struct Entry {
    u64 low{}, high{};
};

static_assert(sizeof(Entry) == 16);
constexpr u32 translation = 1u << 31, set_root = 1u << 30, queued = 1u << 26;
constexpr u32 remapping = 1u << 25, set_interrupts = 1u << 24, compatibility = 1u << 23;
constexpr u32 command = 0x18, status = 0x1c, faults = 0x34, tail = 0x88;
constexpr u64 address_mask = 0x000ffffffffff000ull;

struct Unit {
    Registers registers;
    Entry *buses{}, *interrupts{}, *queue{};
    u64 completion{};
    u32 producer{}, ticket{}, enabled{};
    unsigned flush_size{}, levels{};
    u64 physical_limit{}, iova_limit{};
    unsigned domains{};
    u8 destination{};
    bool failed{};
};

constinit Unit unit;
// Only domain publication and retirement touch the hardware invalidation
// queue. Data, doorbells and IRQ acknowledgement never acquire this lock.
constinit BlockingLock updates{contention::Group::device};

void publish(const void *data, usize bytes) {
    if (!unit.flush_size)
        return;
    const auto start = reinterpret_cast<u64>(data);
    for (auto p = align_down(start, unit.flush_size); p < start + bytes; p += unit.flush_size)
        asm volatile("clflush (%0)" : : "r"(p) : "memory");
}

void order() {
    asm volatile("mfence" ::: "memory");
}

template <class Done> bool wait(Done done) {
    const auto start = monotonic::counter();
    while (!done()) {
        if (monotonic::convert(monotonic::counter() - start, counter_scale()) >=
            100 * monotonic::ms)
            return false;
        relax();
    }
    return true;
}

bool issue(u32 bits) {
    unit.registers.write<u32>(command, unit.enabled | bits);
    const auto expected = unit.enabled | bits;
    return wait([&] {
        return (unit.registers.read<u32>(status) & (expected | compatibility)) == expected;
    });
}

void enqueue(Entry item) {
    auto &entry = unit.queue[unit.producer];
    entry = item;
    publish(&entry, sizeof(entry));
    unit.producer = (unit.producer + 1) % (page_size / sizeof(Entry));
}

bool invalidate() {
    if (unit.failed)
        return false;
    // One fenced batch at a time. The completion write is coherent even on
    // a unit that requires explicit cache writeback of the queue itself.
    enqueue({1 | (1 << 4)});            // global context cache
    enqueue({2 | (1 << 4) | (3 << 6)}); // IOTLB with read and write drain
    enqueue({4});                       // interrupt entry cache
    const auto expected = ++unit.ticket;
    enqueue({5 | (3 << 5) | (u64(expected) << 32), unit.completion});
    order();
    unit.registers.write<u64>(tail, unit.producer * sizeof(Entry));
    const auto *word = vm::direct<volatile u32>(unit.completion);
    if (!wait([&] { return *word == expected; })) {
        unit.failed = true;
        XC_LOG(Error, debugcon, "VT-d invalidation failed, status={:#x}",
               unit.registers.read<u32>(faults));
        return false;
    }
    order();
    return true;
}

Entry interrupt_entry(u16 source, unsigned line, bool level) {
    // Require a full 16-bit requester-ID match. The destination occupies
    // bits 47:40 when extended interrupt mode is disabled.
    const auto vector = irq_base + line;
    return {1 | (u64(level) << 4) | (u64(vector) << 16) | (u64(unit.destination) << 40),
            source | (1u << 18)};
}

void release_tree(u64 root, unsigned level) {
    const auto *entries = vm::direct<u64>(root);
    if (level > 1)
        for (usize i = 0; i < page_size / sizeof(u64); ++i)
            if (entries[i])
                release_tree(entries[i] & address_mask, level - 1);
    vm::release(root);
}

u64 new_page() {
    if (vm::under_pressure())
        return 0;
    vm::OwnedFrame frame{vm::allocate()};
    return frame.get() < unit.physical_limit ? frame.release() : 0;
}

Status build(u64 root, vm::Region &memory) {
    for (u64 offset = 0; offset < memory.length; offset += page_size) {
        const u64 iova = first_iova + offset;
        auto *table = vm::direct<u64>(root);
        for (unsigned level = unit.levels; level > 1; --level) {
            auto &entry = table[(iova >> (12 + 9 * (level - 1))) & 511];
            if (!entry) {
                const auto next = new_page();
                if (!next)
                    return Status::no_memory;
                entry = next | 3;
            }
            table = vm::direct<u64>(entry & address_mask);
        }
        // Don't materialize a caller's sparse region during a failed pin.
        const auto frame = memory.frame(offset, false);
        if (!frame || frame >= unit.physical_limit)
            return Status::fault;
        table[(iova >> 12) & 511] = frame | 3;
    }
    return Status::ok;
}

void publish_tree(u64 root, unsigned level) {
    const auto *entries = vm::direct<u64>(root);
    if (level > 1)
        for (usize i = 0; i < page_size / sizeof(u64); ++i)
            if (entries[i])
                publish_tree(entries[i] & address_mask, level - 1);
    publish(entries, page_size);
}

// First publish all payload bits, then presence. Removal clears presence
// before any page or source ID can be reused.
void install(Entry &slot, Entry entry) {
    // Clearing the validator while P is set would briefly admit all
    // sources. On removal retain the old high word until the next install.
    if (entry.low)
        slot.high = entry.high;
    __atomic_store_n(&slot.low, entry.low, __ATOMIC_RELEASE);
    publish(&slot, sizeof(slot));
}
} // namespace

bool initialize_remapper(const boot::Info &info, const Topology &topology) {
    const auto &acpi = topology.remapper;
    if (!acpi.registers || !counter_scale())
        return false;
    Registers regs{vm::map_mmio(info, {acpi.registers, page_size})};
    if (!regs || regs.read<u32>(status))
        return false;
    const auto cap = regs.read<u64>(8), ext = regs.read<u64>(16);
    constexpr u64 drain = 3ull << 54, features = (1 << 1) | (1 << 3);
    if ((ext & features) != features || (cap & drain) != drain || !(cap & (3 << 9)))
        return false;
    if (!(ext & 1)) {
        unsigned a, b, c, d;
        if (!__get_cpuid(1, &a, &b, &c, &d) || !(d & (1u << 19)) || !(b & 0xff00))
            return false;
        unit.flush_size = ((b >> 8) & 255) * 8;
    }
    unit.levels = cap & (1u << 10) ? 4 : 3;
    const auto width = min(12 + unit.levels * 9, ((cap >> 16) & 63) + 1);
    if (width <= 32 || (cap & 7) == 7)
        return false;
    unit.iova_limit = u64{1} << width;
    unit.domains = 1u << (4 + 2 * (cap & 7));
    unit.physical_limit = u64{1} << acpi.host_width;
    unit.destination = topology.ids[0];
    unit.registers = regs;

    vm::OwnedFrame root{new_page()}, ir{new_page()}, queue{new_page()}, done{new_page()};
    if (!root || !ir || !queue || !done)
        return false;
    unit.buses = vm::direct<Entry>(root.get());
    unit.interrupts = vm::direct<Entry>(ir.get());
    unit.queue = vm::direct<Entry>(queue.get());
    unit.completion = done.get();
    for (unsigned line = 0; line < irq_count; ++line)
        unit.interrupts[line] =
            interrupt_entry(acpi.ioapic_source, line, topology.isa[line].flags & (1 << 15));
    publish(unit.buses, page_size);
    publish(unit.interrupts, page_size);
    publish(unit.queue, page_size);
    order();

    // Hardware may still reference these frames after a command timeout.
    // The four controller pages are machine-lifetime allocations from here.
    (void)done.release();
    regs.write<u64>(0x20, root.release());
    if (!issue(set_root))
        return false;
    regs.write<u64>(tail, 0);
    regs.write<u64>(0x90, queue.release());
    unit.enabled = queued;
    if (!issue(0))
        return false;
    regs.write<u64>(0xb8, ir.release() | 7); // 256 remapping entries
    if (!issue(set_interrupts) || !invalidate())
        return false;
    unit.enabled |= translation;
    if (!issue(0))
        return false;
    unit.enabled |= remapping;
    if (!issue(0))
        panic("indeterminate interrupt remapping state");
    return true;
}

Status attach(Domain &domain, u16 requester, unsigned line, vm::Region &region) {
    if (domain.root)
        return Status::busy;
    if (region.exclusive)
        return Status::denied;
    if (unsigned(requester >> 8) >= unit.domains)
        return Status::limit;
    if (region.length > unit.iova_limit - first_iova)
        return Status::too_large;
    vm::OwnedFrame context{new_page()};
    const auto root = new_page();
    if (!root)
        return Status::no_memory;
    ScopeExit rollback{[&] { release_tree(root, unit.levels); }};
    if (!context)
        return Status::no_memory;
    if (const auto rc = build(root, region); rc != Status::ok)
        return rc;
    const unsigned bus = requester >> 8;
    auto *entries = vm::direct<Entry>(context.get());
    entries[requester & 255] = {root | 1, (bus << 8) | (unit.levels - 2)};
    publish(entries, page_size);
    if (unit.flush_size)
        publish_tree(root, unit.levels);
    order();

    BlockingGuard guard(updates);
    if (unit.failed || unit.buses[bus].low || unit.interrupts[line].low)
        return Status::unavailable;
    region.retain();
    domain = {context.release(), root, &region};
    rollback.release();
    install(unit.interrupts[line], interrupt_entry(requester, line, false));
    install(unit.buses[bus], {domain.context | 1});
    // On failure the unit is quarantined with its memory still pinned.
    return invalidate() ? Status::ok : Status::unavailable;
}

bool detach(Domain &domain, u16 requester, unsigned line, bool stopped) {
    if (!domain.root)
        return stopped;
    {
        BlockingGuard guard(updates);
        install(unit.buses[requester >> 8], {});
        install(unit.interrupts[line], {});
        if (!invalidate() || !stopped)
            return false;
    }
    release_tree(domain.root, unit.levels);
    vm::release(domain.context);
    domain.region->drop();
    domain = {};
    return true;
}
} // namespace kernel::arch::pci
