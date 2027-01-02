#include <bit>
#include <float.h>
#include <math.h>
#include <stdint.h>

extern "C" float ceilf(float value) noexcept {
    static_assert(FLT_RADIX == 2 && FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128);
    const auto bits = std::bit_cast<uint32_t>(value);
    const auto exponent = (bits >> 23) & 255;
    if (exponent == 255)
        return value + value; // Preserve infinities and quiet signaling NaNs.
    if (exponent >= 127 + 23 || !(bits & 0x7fffffff))
        return value;
    const bool negative = bits >> 31;
    if (exponent < 127)
        return negative ? -0.0f : 1.0f;
    // Adding the fractional mask carries precisely when the fraction is nonzero.
    const auto fraction = (1u << (127 + 23 - exponent)) - 1;
    return std::bit_cast<float>((bits + (negative ? 0 : fraction)) & ~fraction);
}
