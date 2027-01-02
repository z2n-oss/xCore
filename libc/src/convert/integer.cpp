#include "ascii.hpp"
#include <errno.h>
#include <inttypes.h>
#include <limits>
#include <stdlib.h>

namespace {
using namespace xc::libc;

enum class Error { none, invalid_base, range };

struct Number {
    uintmax_t value;
    const char *end;
    Error error{};
};

// Only consume a prefix if a digit follows it. In "0x!" the zero still
// converts and the end pointer must identify the x.
unsigned radix(const char *&p, unsigned base) {
    if (*p == '0') {
        if ((!base || base == 16) && (p[1] == 'x' || p[1] == 'X') && ascii::digit(p[2]) < 16) {
            p += 2;
            return 16;
        }
        if ((!base || base == 2) && (p[1] == 'b' || p[1] == 'B') && ascii::digit(p[2]) < 2) {
            p += 2;
            return 2;
        }
        if (!base)
            return 8;
    }
    return base ? base : 10;
}

Number scan(const char *text, int base, uintmax_t maximum, bool signed_value) {
    if (base && (base < 2 || base > 36))
        return {0, text, Error::invalid_base};
    auto *p = text;
    while (ascii::space(*p))
        ++p;
    const bool negative = *p == '-';
    if (negative || *p == '+')
        ++p;
    const auto scale = radix(p, base);
    const auto *first = p;
    const bool negative_limit = negative && signed_value;
    const uintmax_t limit = maximum + negative_limit;
    uintmax_t n = 0;
    for (;; ++p) {
        const auto digit = ascii::digit(*p);
        if (digit >= scale)
            break;
        if (__builtin_mul_overflow(n, scale, &n) || __builtin_add_overflow(n, digit, &n) ||
            n > limit) {
            // Overflow fixes the value, but the caller still needs the
            // first unconverted byte after the entire run of digits.
            do {
                ++p;
            } while (ascii::digit(*p) < scale);
            return {negative_limit ? 0 - limit : maximum, p, Error::range};
        }
    }
    // Unsigned negation also represents the magnitude of a signed minimum.
    return {negative ? 0 - n : n, p == first ? text : p};
}

template <class T> T convert(const char *text, char **end, int base) {
    using Limits = std::numeric_limits<T>;
    const auto number = scan(text, base, Limits::max(), Limits::is_signed);
    if (end)
        *end = const_cast<char *>(number.end);
    if (number.error != Error::none)
        errno = number.error == Error::invalid_base ? EINVAL : ERANGE;
    return static_cast<T>(number.value);
}
} // namespace

extern "C" {
int atoi(const char *text) noexcept {
    return convert<int>(text, nullptr, 10);
}

long atol(const char *text) noexcept {
    return convert<long>(text, nullptr, 10);
}

long long atoll(const char *text) noexcept {
    return convert<long long>(text, nullptr, 10);
}

long strtol(const char *text, char **end, int base) noexcept {
    return convert<long>(text, end, base);
}

unsigned long strtoul(const char *text, char **end, int base) noexcept {
    return convert<unsigned long>(text, end, base);
}

long long strtoll(const char *text, char **end, int base) noexcept {
    return convert<long long>(text, end, base);
}

unsigned long long strtoull(const char *text, char **end, int base) noexcept {
    return convert<unsigned long long>(text, end, base);
}

intmax_t strtoimax(const char *text, char **end, int base) noexcept {
    return convert<intmax_t>(text, end, base);
}

uintmax_t strtoumax(const char *text, char **end, int base) noexcept {
    return convert<uintmax_t>(text, end, base);
}

intmax_t imaxabs(intmax_t value) noexcept {
    return value < 0 ? -value : value;
}

imaxdiv_t imaxdiv(intmax_t numerator, intmax_t denominator) noexcept {
    return {numerator / denominator, numerator % denominator};
}
}
