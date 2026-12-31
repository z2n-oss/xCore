#pragma once
#include "instructions.hpp"

namespace kernel::arch {
// Selected once by the bootstrap CPU before releasing the other CPUs.
// All possible destinations of a migrating thread must agree.
inline constinit bool fsgsbase;

struct ThreadBases {
    u64 fs{}, gs{};

    // The software FS value is authoritative only in MSR mode.
    u64 pointer() const {
        if (!fsgsbase)
            return fs;
        u64 value;
        asm volatile("rdfsbase %0" : "=r"(value)::"memory");
        return value;
    }

    void set_pointer(u64 value) {
        if (pointer() == value)
            return;
        if (fsgsbase)
            asm volatile("wrfsbase %0" ::"r"(value) : "memory");
        else {
            fs = value;
            write_msr(0xc0000100, value);
        }
    }

    // Trap entry parked user GS in IA32_KERNEL_GS_BASE. IF stays clear.
    // Both swap windows are single, register-only instructions. Kernel
    // code must not access a CPU-local object inside either window.
    void save() {
        if (fsgsbase)
            asm volatile("rdfsbase %0; swapgs; rdgsbase %1; swapgs" : "=r"(fs), "=r"(gs)::"memory");
    }

    void load() const {
        if (fsgsbase)
            asm volatile("wrfsbase %0; swapgs; wrgsbase %1; swapgs" ::"r"(fs), "r"(gs) : "memory");
        else
            write_msr(0xc0000100, fs);
    }
};
} // namespace kernel::arch
