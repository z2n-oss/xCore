#pragma once
#include <xc/base.hpp>
#include <xc/boot/protocol.hpp>

namespace kernel::arch {
using namespace xc;
inline constexpr unsigned timer_vector = 48, tlb_vector = 49, wake_vector = 50;
inline constexpr unsigned irq_base = 64, irq_count = 16, device_vectors = 64;
void initialize_isolation(const boot::Info &info);
inline constexpr unsigned syscall_vector = 256;
inline constexpr unsigned period_ms = 5;

struct Frame {
    u64 r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rbp, rbx, rdx, rcx, rax;
    u64 vector, error, rip, cs, flags, rsp, ss;

    constexpr bool can_sysret() const {
        // Only the native SYSCALL frame duplicates IP and flags in RCX/R11.
        // Keep IRET for debug flags, unusual segment state and exceptions.
        constexpr u64 ordinary = 0xed7; // status bits, fixed bit 1, IF and DF
        constexpr u64 user_limit = 1ull << 47;
        return vector == syscall_vector && cs == 35 && ss == 27 && rcx == rip && r11 == flags &&
               (flags & 0x202) == 0x202 && !(flags & ~ordinary) && rip < user_limit &&
               rsp < user_limit;
    }
};

static_assert(sizeof(Frame) == 22 * sizeof(u64) && offsetof(Frame, rip) == 17 * 8);

static_assert(offsetof(Frame, rsp) - offsetof(Frame, vector) == 40);

struct alignas(16) Fpu {
    u16 control{};
    u8 prefix[22]{};
    u32 mxcsr{};
    u8 rest[484]{};

    void save() { asm volatile("fxsave64 %0" : "=m"(*this)); }

    void load() const { asm volatile("fxrstor64 %0" ::"m"(*this)); }
};

static_assert(sizeof(Fpu) == 512 && offsetof(Fpu, mxcsr) == 24);

void initialize(const boot::Info &info, u64 root);
[[noreturn]] void start();
unsigned cpu();
unsigned cpu_count();
// Bit zero addresses CPU base. Return the number of ICR writes.
unsigned notify_peers(u64 targets, unsigned vector, unsigned base = 0);
u64 counter_scale();
void arm_timer(u64 origin, u64 deadline_ns);
void end_interrupt();

struct IoRange {
    u32 first{}, count{};
    constexpr bool operator==(const IoRange &) const = default;
};

u32 irq_pin(unsigned line);
void route_interrupt(unsigned line, bool enable);
void select_io(IoRange range);
void halt_others();
[[noreturn]] void shutdown();

extern "C" [[noreturn]] void resume_user(Frame *frame);
extern "C" [[noreturn]] void resume_call(Frame *frame);
extern "C" [[noreturn]] void idle();
} // namespace kernel::arch

namespace kernel {
[[noreturn]] void enter_scheduler();
}
