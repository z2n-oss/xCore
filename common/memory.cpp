#include <xc/detail/bytes.hpp>

using namespace xc;

extern "C" void *memset(void *dst, int value, usize n) noexcept {
    detail::fill_bytes(dst, static_cast<u8>(value), n);
    return dst;
}

extern "C" void *memcpy(void *dst, const void *src, usize n) noexcept {
    detail::copy_forward(dst, src, n);
    return dst;
}

extern "C" void *memmove(void *dst, const void *src, usize n) noexcept {
    detail::move_bytes(dst, src, n);
    return dst;
}

extern "C" int memcmp(const void *a, const void *b, usize n) noexcept {
    auto *p = static_cast<const u8 *>(a);
    auto *q = static_cast<const u8 *>(b);
    for (usize i = 0; i < n; ++i)
        if (p[i] != q[i])
            return p[i] - q[i];
    return 0;
}
