#pragma once
#include <xc/base.hpp>

namespace xc::detail {
// The same scalar x86-64 paths serve the firmware adapter, kernel and
// freestanding runtime. In particular no live SIMD state is needed here.
inline void fill_bytes(void *dst, u8 value, usize size) {
    auto *p = static_cast<u8 *>(dst);
    if (size >= 8) {
        auto words = size / 8;
        const auto pattern = u64(value) * 0x0101010101010101ull;
        asm volatile("rep stosq" : "+D"(p), "+c"(words) : "a"(pattern) : "memory");
        size %= 8;
    }
    while (size--)
        *p++ = value;
}

template <usize N> inline void copy_group(u8 *dst, const u8 *src) {
    u8 part[N];
    __builtin_memcpy_inline(part, src, N);
    __builtin_memcpy_inline(dst, part, N);
}

inline void copy_forward(void *dst, const void *src, usize size) {
    auto *p = static_cast<u8 *>(dst);
    auto *q = static_cast<const u8 *>(src);
    if (size >= 1024) {
        auto words = size / 8;
        asm volatile("rep movsq" : "+D"(p), "+S"(q), "+c"(words)::"memory");
        size %= 8;
    }
    while (size >= 32) {
        copy_group<32>(p, q);
        size -= 32;
        p += 32;
        q += 32;
    }
    while (size >= 8) {
        copy_group<8>(p, q);
        size -= 8;
        p += 8;
        q += 8;
    }
    while (size--)
        *p++ = *q++;
}

inline void move_bytes(void *dst, const void *src, usize size) {
    if (dst == src || !size)
        return;
    if (reinterpret_cast<usize>(dst) - reinterpret_cast<usize>(src) >= size) {
        copy_forward(dst, src, size);
        return;
    }

    // Backward overlap. Load the entire group before storing any of it.
    // Keep the direction flag clear even across an interrupt.
    auto *p = static_cast<u8 *>(dst);
    auto *q = static_cast<const u8 *>(src);
    while (size >= 32) {
        size -= 32;
        copy_group<32>(p + size, q + size);
    }
    while (size >= 8) {
        size -= 8;
        copy_group<8>(p + size, q + size);
    }
    while (size) {
        --size;
        p[size] = q[size];
    }
}
} // namespace xc::detail
