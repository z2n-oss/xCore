#pragma once

#include <stddef.h>
#include <stdint.h>

namespace xc {
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using i32 = int32_t;
using i64 = int64_t;
using usize = size_t;

// Logical IDs include zero. The population needs one more value than an ID.
using CpuId = u16;
inline constexpr unsigned cpu_id_count = 1u << (sizeof(CpuId) * 8);

inline constexpr usize page_size = 4096;

// A full word and an empty suffix are both valid bitmap boundaries.
constexpr u64 low_bits(usize count) {
    return count >= 64 ? ~u64{} : (u64{1} << count) - 1;
}

constexpr usize align_down(usize n, usize a = page_size) {
    return n & ~(a - 1);
}

constexpr usize align_up(usize n, usize a = page_size) {
    return align_down(n + a - 1, a);
}

constexpr usize min(usize a, usize b) {
    return a < b ? a : b;
}

constexpr usize max(usize a, usize b) {
    return a > b ? a : b;
}

struct Bytes {
    const u8 *data;
    usize size;

    constexpr bool contains(usize offset, usize length) const {
        return offset <= size && length <= size - offset;
    }
};
} // namespace xc
