#pragma once
#include <xc/base.hpp>

namespace services::ext2 {
using namespace xc;

// On-disk ext2 records are little endian. No host layout or alignment is assumed.
constexpr u16 load16(const u8 *p) {
    return u16(p[0]) | (u16(p[1]) << 8);
}

constexpr u32 load32(const u8 *p) {
    return u32(load16(p)) | (u32(load16(p + 2)) << 16);
}

constexpr void store16(u8 *p, u16 value) {
    p[0] = u8(value);
    p[1] = u8(value >> 8);
}

constexpr void store32(u8 *p, u32 value) {
    store16(p, u16(value));
    store16(p + 2, u16(value >> 16));
}
} // namespace services::ext2
