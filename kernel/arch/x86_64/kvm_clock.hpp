#pragma once
#include "instructions.hpp"
#include <xc/boot/protocol.hpp>
#include <xc/clock.hpp>
#include <cpuid.h>
#include <new>

namespace kernel::arch::kvm {
// MSR_KVM_SYSTEM_TIME_NEW, registered only during CPU startup.
struct TimeInfo {
    u32 version, reserved;
    u64 timestamp, system_ns;
    u32 multiplier;
    signed char shift;
    u8 flags;
    u16 padding;
};

static_assert(sizeof(TimeInfo) == 32 && offsetof(TimeInfo, flags) == 29);

struct Counter {
    u64 scale{}, timestamp{}, system_ns{};

    // The guest exports one conversion. A per-vCPU offset or rate
    // would instead require distinct clocks and migration protection.
    constexpr bool agrees(const Counter &other) const {
        if (!scale || scale != other.scale)
            return false;
        const auto &first = timestamp <= other.timestamp ? *this : other;
        const auto &last = timestamp <= other.timestamp ? other : *this;
        if (last.system_ns < first.system_ns)
            return false;
        const auto ns = last.system_ns - first.system_ns;
        const auto elapsed = monotonic::convert(last.timestamp - first.timestamp, scale);
        // The two independent timestamps are rounded to integer ns.
        return (elapsed > ns ? elapsed - ns : ns - elapsed) <= 1;
    }
};

inline Counter probe(u64 address) {
    u32 a, b, c, d;
    __cpuid(1, a, b, c, d);
    if (!(c & (1u << 31)))
        return {};
    __cpuid(0x40000000, a, b, c, d);
    if (a < 0x40000001 || b != 0x4b4d564b || c != 0x564b4d56 || d != 0x4d)
        return {};
    __cpuid(0x40000001, a, b, c, d);
    constexpr u32 required = (1u << 3) | (1u << 24);
    if ((a & required) != required)
        return {};
    const volatile auto *info =
        ::new (reinterpret_cast<void *>(boot::direct_base + address)) TimeInfo{};
    constexpr u32 msr = 0x4b564d01;
    write_msr(msr, address | 1);
    // Unregister before publishing online and releasing the startup page.
    write_msr(msr, 0);
    const auto version = info->version;
    const auto multiplier = u64{info->multiplier};
    const auto shift = info->shift;
    const auto time = info->timestamp;
    const auto ns = info->system_ns;
    if (!(info->flags & 1) || !version || (version & 1) || version != info->version || shift > 31 ||
        shift < -31)
        return {};
    return {shift >= 0 ? multiplier << shift : multiplier >> -shift, time, ns};
}
} // namespace kernel::arch::kvm
