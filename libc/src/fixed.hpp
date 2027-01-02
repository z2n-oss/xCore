#pragma once
#include <limits>
#include <stddef.h>

namespace xc::libc {
// The smallest subnormal sets a bound on the exact decimal fraction.
// Larger precisions are represented as trailing zeros, never allocated.
template <class T> struct Fixed {
    using Limits = std::numeric_limits<T>;
    static constexpr int fraction = Limits::digits - Limits::min_exponent;
    static_assert(fraction >= Limits::max_exponent10 + Limits::digits);

    char bytes[fraction + 4];
    const char *data;
    size_t size, zeros;

    Fixed(T value, int precision, bool point, bool upper);
    Fixed(const Fixed &) = delete;
    Fixed &operator=(const Fixed &) = delete;
};
} // namespace xc::libc
