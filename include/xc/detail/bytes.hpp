#pragma once
#include <xc/base.hpp>

namespace xc::detail {
// Firmware and the kernel use general registers only. The runtime can
// also use the baseline SIMD registers enabled by its target.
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

// Load both words before either store. Typed locals keep unaligned
// accesses valid and let Clang hold each word in registers.
template <class T> inline void copy_ends(u8 *dst, const u8 *src, usize size) {
    const auto offset = size - sizeof(T);
    T first, last;
    __builtin_memcpy_inline(&first, src, sizeof(T));
    __builtin_memcpy_inline(&last, src + offset, sizeof(T));
    __builtin_memcpy_inline(dst, &first, sizeof(T));
    __builtin_memcpy_inline(dst + offset, &last, sizeof(T));
}

template <bool backward> inline void copy_chunks(u8 *dst, const u8 *src, usize size) {
    using Word = unsigned __int128;
    constexpr auto block = 2 * sizeof(Word);
    // Two groups cover one cache line without expanding the short path.
#pragma clang loop unroll_count(2)
    while (size > block) {
        size -= block;
        if constexpr (backward)
            copy_ends<Word>(dst + size, src + size, block);
        else {
            copy_ends<Word>(dst, src, block);
            dst += block;
            src += block;
        }
    }
    // The final pair covers the remainder without crossing either edge.
    // Its words may overlap. Exact powers of two use two distinct halves.
    if (size > sizeof(Word))
        copy_ends<Word>(dst, src, size);
    else if (size > 8)
        copy_ends<u64>(dst, src, size);
    else if (size > 4)
        copy_ends<u32>(dst, src, size);
    else if (size > 2)
        copy_ends<u16>(dst, src, size);
    else if (size == 2)
        copy_ends<u8>(dst, src, size);
    else if (size)
        *dst = *src;
}

inline void copy_forward(void *dst, const void *src, usize size) {
    auto *p = static_cast<u8 *>(dst);
    auto *q = static_cast<const u8 *>(src);
    if (size >= 1024)
        asm volatile("rep movsb" : "+D"(p), "+S"(q), "+c"(size)::"memory");
    else
        copy_chunks<false>(p, q, size);
}

inline void move_bytes(void *dst, const void *src, usize size) {
    if (dst == src || !size)
        return;
    const auto d = reinterpret_cast<usize>(dst), s = reinterpret_cast<usize>(src);
    auto *p = static_cast<u8 *>(dst);
    auto *q = static_cast<const u8 *>(src);
    // The unsigned difference is small only in the direction of overlap.
    // Keep DF clear even when moving right. Reserve REP for disjoint ranges.
    if (d - s < size)
        copy_chunks<true>(p, q, size);
    else if (s - d < size)
        copy_chunks<false>(p, q, size);
    else
        copy_forward(dst, src, size);
}
} // namespace xc::detail
