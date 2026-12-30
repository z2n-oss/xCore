#include <xc/base.hpp>

using namespace xc;

extern "C" void *memset(void *dst, int value, usize n) {
    auto *p = static_cast<u8 *>(dst);
    for (usize i = 0; i < n; ++i)
        p[i] = static_cast<u8>(value);
    return dst;
}

extern "C" void *memcpy(void *dst, const void *src, usize n) {
    auto *p = static_cast<u8 *>(dst);
    auto *q = static_cast<const u8 *>(src);
    for (usize i = 0; i < n; ++i)
        p[i] = q[i];
    return dst;
}

extern "C" void *memmove(void *dst, const void *src, usize n) {
    auto *p = static_cast<u8 *>(dst);
    auto *q = static_cast<const u8 *>(src);
    if (p <= q)
        return memcpy(dst, src, n);
    while (n) {
        --n;
        p[n] = q[n];
    }
    return dst;
}

extern "C" int memcmp(const void *a, const void *b, usize n) {
    auto *p = static_cast<const u8 *>(a);
    auto *q = static_cast<const u8 *>(b);
    for (usize i = 0; i < n; ++i)
        if (p[i] != q[i])
            return p[i] - q[i];
    return 0;
}
