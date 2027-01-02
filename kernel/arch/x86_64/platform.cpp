#include "platform.hpp"
#include "acpi.hpp"
#include "pci/remap.hpp"
#include "pci/bus.hpp"
#include "destination.hpp"
#include "instructions.hpp"
#include "kvm_clock.hpp"
#include "alarm.hpp"
#include "diag/print.hpp"
#include "thread_bases.hpp"
#include "arch/per_cpu.hpp"
#include <cpuid.h>
#include <xc/memory.hpp>
#include <xc/clock.hpp>

namespace kernel::arch {
namespace {
struct [[gnu::packed]] Descriptor {
    u16 limit;
    u64 base;
};

struct [[gnu::packed]] Gate {
    u16 offset, selector;
    u8 ist, type;
    u16 middle;
    u32 high, reserved;
};

struct [[gnu::packed]] TaskState {
    u32 reserved0;
    u64 rsp[3], reserved1, ist[7], reserved2;
    u16 reserved3, bitmap_offset;
    // All 65536 I/O ports followed by the required all-ones sentinel.
    u8 bitmap[8193];
};

static_assert(offsetof(TaskState, bitmap) == 104);

struct alignas(64) Local {
    u64 stack_top;
    u64 user_stack;
    CpuId id;
    bool online;
    bool supports_bases, supports_deadline;
    kvm::Counter counter;
    u64 stamp;
    u64 gdt[7];
    TaskState tss;
    IoRange io;
    alignas(16) u8 emergency[8192];
    alignas(16) u8 stack[32768];
};

static_assert(offsetof(Local, user_stack) == 8 && offsetof(Local, id) == 16);

alignas(16) Gate idt[256];
constinit PerCpu<Local> locals;
Topology topology;
u64 kernel_table, clock_probe;
u32 timer_count;
u64 scale;
bool use_deadline;
bool ready;
bool apic_live;
bool interrupt_remapping;
constexpr u32 mask = 1 << 16;

extern "C" void load_gdt(const Descriptor *);
extern "C" void ap_enter();
extern "C" void syscall_entry();
extern "C" u64 isr_table[256];
extern "C" const u8 ap_start[], ap_long[], ap_params[], ap_gdt[], ap_end[];

volatile u32 &lapic(u32 offset) {
    return *reinterpret_cast<volatile u32 *>(boot::direct_base + topology.lapic + offset);
}

void enable_apic() {
    const u64 base = read_msr(0x1b);
    if (base & (1u << 10))
        panic("x2APIC mode unsupported");
    if ((base & ~0xfffull) != topology.lapic)
        panic("inconsistent local APIC address");
    if (!(base & (1u << 11)))
        write_msr(0x1b, base | (1u << 11));
}

unsigned pin_count() {
    auto *io = reinterpret_cast<volatile u32 *>(boot::direct_base + topology.ioapic);
    io[0] = 1; // IOAPICVER
    const auto pins = ((io[4] >> 16) & 255) + 1;
    // IOREGSEL provides eight bits and each route uses two registers.
    if (pins > (256 - 0x10) / 2)
        panic("unsupported I/O APIC redirection table");
    for (const auto &route : topology.isa)
        if (route.pin >= pins)
            panic("ISA route outside primary I/O APIC");
    return pins;
}

void io_write(u32 index, u32 value) {
    auto *io = reinterpret_cast<volatile u32 *>(boot::direct_base + topology.ioapic);
    io[0] = index;
    io[4] = value;
}

void send(u32 id, u32 data) {
    while (lapic(0x300) & (1 << 12))
        relax();
    // In shorthand mode the destination field is ignored.
    if (!(data & (3u << 18)))
        lapic(0x310) = id << 24;
    lapic(0x300) = data;
}

// PIT channel 2 is used only at boot. The speaker stays disconnected.
void delay(u16 count) {
    u8 bits = in8(0x61) & ~3u;
    out8(0x61, bits);
    out8(0x43, 0xb0);
    out8(0x42, count);
    out8(0x42, count >> 8);
    out8(0x61, bits | 1);
    for (u32 n = 0; n < 10000000; ++n)
        if (in8(0x61) & 0x20)
            return;
    panic("PIT unavailable");
}

void configure(unsigned index) {
    auto &state = locals[index];
    state.id = index;
    u32 a, b, c, d;
    state.supports_deadline = __get_cpuid(1, &a, &b, &c, &d) && (c & bit_TSCDeadline);
    state.supports_bases = __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & bit_FSGSBASE);
    state.stack_top = reinterpret_cast<u64>(state.stack + sizeof(state.stack));
    auto &tss = state.tss;
    tss.rsp[0] = state.stack_top;
    tss.ist[0] = reinterpret_cast<u64>(state.emergency + sizeof(state.emergency));
    tss.bitmap_offset = offsetof(TaskState, bitmap);
    memset(tss.bitmap, 0xff, sizeof(tss.bitmap));
    auto base = reinterpret_cast<u64>(&tss);
    state.gdt[1] = 0x00af9a000000ffff; // kernel code
    state.gdt[2] = 0x00cf92000000ffff; // kernel data
    state.gdt[3] = 0x00cff2000000ffff; // user data
    state.gdt[4] = 0x00affa000000ffff; // user code
    state.gdt[5] = (sizeof(tss) - 1) | ((base & 0xffffff) << 16) | (0x89ull << 40) |
                   ((base & 0xff000000) << 32);
    state.gdt[6] = base >> 32;
    Descriptor gdtr{sizeof(state.gdt) - 1, reinterpret_cast<u64>(state.gdt)};
    load_gdt(&gdtr);
    write_msr(0xc0000101, reinterpret_cast<u64>(&state)); // GS base
    write_msr(0xc0000102, 0);
    write_msr(0xc0000080, read_msr(0xc0000080) | 1); // SCE
    write_msr(0xc0000081, (8ull << 32) | (16ull << 48));
    write_msr(0xc0000082, reinterpret_cast<u64>(syscall_entry));
    write_msr(0xc0000084, 0x47700); // mask TF, IF, DF, IOPL, NT, AC
    Descriptor idtr{sizeof(idt) - 1, reinterpret_cast<u64>(idt)};
    asm volatile("lidt %0" ::"m"(idtr));
    u64 cr0, cr4;
    asm volatile("mov %%cr0, %0; mov %%cr4, %1" : "=r"(cr0), "=r"(cr4));
    cr0 = (cr0 & ~12ull) | 0x10022;
    // Keep AVX disabled. Enable user segment base writes only after
    // all processors have reported support.
    cr4 = (cr4 & ~((1ull << 18) | (1ull << 16) | (1ull << 17))) | 0x600;
    asm volatile("mov %0, %%cr0; mov %1, %%cr4; fninit" ::"r"(cr0), "r"(cr4) : "memory");
    lapic(0xe0) = 0xffffffff;
    lapic(0xd0) = xapic::logical_id(index, topology.count);
    lapic(0xf0) = 0x1ff;
    lapic(0x80) = 0;
    lapic(0x350) = mask;
    lapic(0x360) = mask;
    lapic(0x370) = mask;
    lapic(0x320) = mask | timer_vector;
    lapic(0x3e0) = 3; // bus clock divided by 16
    state.counter = kvm::probe(clock_probe);
    state.stamp = monotonic::counter();
    __atomic_store_n(&state.online, true, __ATOMIC_RELEASE);
}

[[noreturn]] void launch() {
    if (fsgsbase) {
        u64 cr4;
        asm volatile("mov %%cr4, %0" : "=r"(cr4));
        asm volatile("mov %0, %%cr4" ::"r"(cr4 | (1ull << 16)) : "memory");
    }
    lapic(0x320) = timer_vector | (use_deadline ? (2u << 17) : scale ? 0 : (1u << 17));
    if (use_deadline)
        asm volatile("mfence" ::: "memory");
    else
        lapic(0x380) = scale ? 0 : timer_count;
    enter_scheduler();
}

extern "C" [[noreturn]] void ap_main(unsigned index) {
    enable_apic();
    if (!index || index >= topology.count || (lapic(0x20) >> 24) != topology.ids[index])
        panic("unexpected AP");
    configure(index);
    while (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE))
        relax();
    launch();
}

void bring_up(const boot::Info &info, unsigned index) {
    struct Params {
        u32 table, target;
        u16 selector, limit;
        u32 gdt;
        u64 stack, entry, root;
        CpuId cpu;
    };

    static_assert(offsetof(Params, stack) == 16 && offsetof(Params, entry) == 24 &&
                  offsetof(Params, root) == 32 && offsetof(Params, cpu) == 40 &&
                  sizeof(Params) == 48);

    const auto size = reinterpret_cast<usize>(ap_end) - reinterpret_cast<usize>(ap_start);
    if (size > page_size - sizeof(kvm::TimeInfo))
        panic("oversized AP trampoline");
    auto *page = reinterpret_cast<u8 *>(boot::direct_base + info.trampoline);
    memcpy(page, ap_start, size);
    const auto offset = [](const u8 *ptr) {
        return reinterpret_cast<usize>(ptr) - reinterpret_cast<usize>(ap_start);
    };
    auto &params = *reinterpret_cast<Params *>(page + offset(ap_params));
    params.table = info.page_table;
    params.target = info.trampoline + offset(ap_long);
    params.gdt = info.trampoline + offset(ap_gdt);
    auto &local = locals[index];
    params.stack = reinterpret_cast<u64>(local.stack + sizeof(local.stack));
    params.entry = reinterpret_cast<u64>(ap_enter);
    params.root = kernel_table;
    params.cpu = index;
    asm volatile("mfence" ::: "memory");
    auto id = topology.ids[index];
    send(id, 0xc500); // INIT, assert
    delay(11932);
    send(id, 0x8500); // INIT, deassert
    const auto sipi = 0x600 | u32(info.trampoline >> 12);
    const auto before = monotonic::counter();
    send(id, sipi);
    delay(240);
    if (!__atomic_load_n(&local.online, __ATOMIC_ACQUIRE))
        send(id, sipi);
    for (int t = 0; t < 1000; ++t) {
        if (__atomic_load_n(&local.online, __ATOMIC_ACQUIRE)) {
            const auto after = monotonic::counter();
            if (local.stamp < before || local.stamp > after)
                local.counter = {};
            return;
        }
        delay(1193);
    }
    panic("AP failed to start");
}
} // namespace

unsigned cpu() {
    u32 index;
    asm volatile("movzwl %%gs:16, %0" : "=r"(index));
    return index;
}

unsigned cpu_count() {
    return topology.count;
}

void initialize_isolation(const boot::Info &info) {
    if (!topology.remapper.registers)
        return;
    interrupt_remapping = pci::initialize_remapper(info, topology);
    if (interrupt_remapping) {
        XC_LOG(Info, debugcon, "xCore: DMA and interrupt remapping active");
        pci::discover(info, topology);
    } else {
        XC_LOG(Warning, debugcon, "xCore: PCI isolation unavailable");
    }
}

u32 irq_pin(unsigned line) {
    return topology.isa[line].pin;
}

void route_interrupt(unsigned line, bool enable) {
    const auto route = topology.isa[line];
    if (interrupt_remapping && enable)
        io_write(0x11 + 2 * route.pin, (line << 17) | (1u << 16));
    io_write(0x10 + 2 * route.pin, (irq_base + line) | route.flags | (enable ? 0 : mask));
}

void select_io(IoRange range) {
    auto &local = locals[cpu()];
    if (range == local.io)
        return;
    auto &bits = local.tss.bitmap;
    if (local.io.count) {
        const auto from = local.io.first / 8;
        memset(&bits[from], 0xff, (local.io.first + local.io.count + 7) / 8 - from);
    }
    if (range.count) {
        const auto first = range.first;
        const auto end = first + range.count;
        memset(&bits[first / 8], 0, (end + 7) / 8 - first / 8);
        bits[first / 8] |= u8((1u << (first % 8)) - 1);
        if (end % 8)
            bits[end / 8] |= u8(0xffu << (end % 8));
    }
    local.io = range;
}

unsigned notify_peers(u64 targets, unsigned vector, unsigned base) {
    if (!targets)
        return 0;
    // Order publications, including PTE edits, before the first APIC write.
    asm volatile("mfence" ::: "memory");
    return xapic::notify(topology, cpu(), targets, base, vector, send);
}

u64 counter_scale() {
    return scale;
}

void arm_timer(u64 origin, u64 deadline_ns) {
    if (use_deadline) {
        write_msr(0x6e0, alarm::counter_target(origin, deadline_ns, scale));
        return;
    }
    const auto current = monotonic::convert(monotonic::counter() - origin, scale);
    const auto ns = deadline_ns > current ? deadline_ns - current : 1;
    lapic(0x380) = alarm::countdown(ns, timer_count, period_ms * monotonic::ms);
}

void end_interrupt() {
    lapic(0xb0) = 0;
}

void halt_others() {
    if (apic_live)
        send(0, (3 << 18) | (4 << 8)); // NMI to other processors
}

[[noreturn]] void shutdown() {
    // The machine can keep executing after the power request exits
    // to QEMU. Nothing may return to an already stopped service tree.
    halt_others();
    out16(0x604, 0x2000);
    halt();
}

void initialize(const boot::Info &info, u64 root) {
    // Frame allocation cannot consult GS until the BSP is configured.
    // Keep cpu_count() at zero throughout early storage reservation.
    const auto found = discover(info.rsdp);
    locals.initialize(found.count);
    topology = found;
    kernel_table = root;
    // Only the processor currently starting can use the last 32 bytes.
    clock_probe = info.trampoline + page_size - sizeof(kvm::TimeInfo);
    enable_apic();
    u32 bsp = lapic(0x20) >> 24;
    for (unsigned i = 0; i < topology.count; ++i)
        if (topology.ids[i] == bsp) {
            topology.ids[i] = topology.ids[0];
            topology.ids[0] = bsp;
            break;
        }
    if (topology.ids[0] != bsp)
        panic("missing BSP");
    for (unsigned i = 0; i < 256; ++i) {
        auto fn = isr_table[i];
        idt[i] = {u16(fn), 8, u8(i == 8), 0x8e, u16(fn >> 16), u32(fn >> 32), 0};
    }
    out8(0x21, 0xff);
    out8(0xa1, 0xff);
    configure(0);
    apic_live = true;
    const auto pins = pin_count();
    for (unsigned pin = 0; pin < pins; ++pin) {
        io_write(0x10 + 2 * pin, mask);
        io_write(0x11 + 2 * pin, bsp << 24);
    }
    for (unsigned i = 1; i < topology.count; ++i)
        bring_up(info, i);
    scale = locals[0].counter.scale;
    use_deadline = true;
    fsgsbase = true;
    for (unsigned i = 0; i < topology.count; ++i) {
        use_deadline &= locals[i].supports_deadline;
        fsgsbase &= locals[i].supports_bases;
        if (!locals[0].counter.agrees(locals[i].counter))
            scale = 0;
    }
    use_deadline &= scale != 0;
    if (use_deadline) {
        XC_LOG(Info, debugcon, "xCore: stable TSC, TSC deadline");
    } else {
        // Account for host scheduling and PIT accesses when we have an
        // independent timeline for the calibration interval.
        lapic(0x380) = ~0u;
        const auto begin = monotonic::counter();
        delay(11932);
        const auto ticks = ~0u - lapic(0x390);
        const auto elapsed =
            scale ? monotonic::convert(monotonic::counter() - begin, scale) : 10 * monotonic::ms;
        if (!elapsed)
            panic("clock calibration");
        timer_count = (ticks * monotonic::ms * period_ms + elapsed / 2) / elapsed;
        if (!timer_count)
            panic("APIC timer calibration");
        if (scale)
            XC_LOG(Info, debugcon, "xCore: stable TSC, LAPIC countdown");
        else
            XC_LOG(Warning, debugcon, "xCore: periodic clock");
    }
    XC_LOG(Info, debugcon, "xCore: CPUs online={:#x}", topology.count);
}

[[noreturn]] void start() {
    __atomic_store_n(&ready, true, __ATOMIC_RELEASE);
    launch();
}
} // namespace kernel::arch
