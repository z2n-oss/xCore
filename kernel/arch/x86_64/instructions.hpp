#pragma once

#include <xc/base.hpp>

namespace kernel::arch {
using namespace xc;

inline void out8(u16 port, u8 value) {
    asm volatile("outb %0, %1" ::"a"(value), "Nd"(port) : "memory");
}

inline u8 in8(u16 port) {
    u8 value;
    asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

inline void out16(u16 port, u16 value) {
    asm volatile("outw %0, %1" ::"a"(value), "Nd"(port) : "memory");
}

inline u64 read_msr(u32 index) {
    u32 low, high;
    asm volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(index));
    return (u64{high} << 32) | low;
}

inline void write_msr(u32 index, u64 value) {
    asm volatile("wrmsr" ::"c"(index), "a"(u32(value)), "d"(u32(value >> 32)) : "memory");
}

inline void set_thread_pointer(u64 address) {
    write_msr(0xc0000100, address); // IA32_FS_BASE
}

inline void switch_root(u64 root) {
    asm volatile("mov %0, %%cr3" ::"r"(root) : "memory");
}

inline void flush_root() {
    u64 root;
    asm volatile("movq %%cr3, %0; movq %0, %%cr3" : "=&r"(root)::"memory");
}

inline void invalidate(u64 va) {
    asm volatile("invlpg (%0)" ::"r"(va) : "memory");
}

inline u64 fault_address() {
    u64 value;
    asm volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

inline void relax() {
    asm volatile("pause" ::: "memory");
}

[[noreturn]] inline void halt() {
    for (;;)
        asm volatile("cli; hlt" ::: "memory");
}
} // namespace kernel::arch
