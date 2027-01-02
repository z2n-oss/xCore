#include "fixed.hpp"
#include <bit>
#include <fenv.h>
#include <stdint.h>
#include <shared/fp_bits.h>
#include <src/__support/float_to_string.h>

namespace {
namespace ll = __llvm_libc;

// Exactly one base-10^9 block. Integer output suppresses leading zeros
// only in its first block. Fractions always include the requested prefix.
char *block(char *out, uint32_t value, unsigned count, bool leading = false) {
    char digits[ll::BLOCK_SIZE];
    for (auto i = ll::BLOCK_SIZE; i;) {
        digits[--i] = char('0' + value % 10);
        value /= 10;
    }
    unsigned begin = 0;
    if (leading)
        while (begin + 1 < count && digits[begin] == '0')
            ++begin;
    for (auto i = begin; i < count; ++i)
        *out++ = digits[i];
    return out;
}

bool round_up(bool negative, bool odd, int digit, bool more) {
    switch (fegetround()) {
    case FE_UPWARD:
        return !negative;
    case FE_DOWNWARD:
        return negative;
    case FE_TOWARDZERO:
        return false;
    default:
        return digit > 5 || (digit == 5 && (odd || more));
    }
}

void increment(char *&start, char *end) {
    while (end != start) {
        if (*--end == '.')
            continue;
        if (*end != '9') {
            ++*end;
            return;
        }
        *end = '0';
    }
    *--start = '1';
}
} // namespace

namespace xc::libc {
template <class T> Fixed<T>::Fixed(T value, int precision, bool point, bool upper) {
    using Bits = ll::fputil::FPBits<T>;
    const Bits bits(value);
    zeros = 0;
    if (bits.is_inf_or_nan()) {
        data = bits.is_inf() ? (upper ? "INF" : "inf") : (upper ? "NAN" : "nan");
        size = 3;
        return;
    }

    auto *start = bytes + 1; // Leave room for a carry into the next decade.
    auto *out = start;
    ll::FloatToString<T> number(value);
    for (int index = int(number.get_positive_blocks()); index;) {
        const auto part = number.get_positive_block(--index);
        if (part || out != start)
            out = block(out, part, ll::BLOCK_SIZE, out == start);
    }
    if (out == start)
        *out++ = '0';
    const char units = out[-1];
    if (precision || point)
        *out++ = '.';

    // Reduce the binary fraction to an odd numerator over 2^places.
    // Its last exact decimal digit is then nonzero, so one extra digit
    // and the known number of places suffice even for half-way cases.
    static_assert(Limits::digits <= 64);
    const auto mantissa = uint64_t(bits.get_explicit_mantissa());
    int places = Bits::FRACTION_LEN - bits.get_explicit_exponent() - std::countr_zero(mantissa);
    if (!mantissa || places < 0)
        places = 0;
    int remaining = precision < places ? precision + 1 : places;
    for (int index = 0; remaining; ++index) {
        const int n = remaining < int(ll::BLOCK_SIZE) ? remaining : int(ll::BLOCK_SIZE);
        out = block(out, number.get_negative_block(index), n);
        remaining -= n;
    }
    if (places > precision) {
        const int digit = *--out - '0';
        const auto last = precision ? out[-1] : units;
        if (round_up(bits.is_neg(), last & 1, digit, places > precision + 1))
            increment(start, out);
    } else {
        zeros = precision - places;
    }
    data = start;
    size = out - start;
}

template struct Fixed<double>;
template struct Fixed<long double>;
} // namespace xc::libc
