#include <errno.h>
#include <fenv.h>
#include <limits>
#include <stdlib.h>
#include <shared/str_to_float.h>

namespace {
template <class T> T parse(const char *text, char **end) {
    const auto result = __llvm_libc::internal::strtofloatingpoint<T>(text);
    if (end)
        *end = const_cast<char *>(text + result.parsed_len);
    if (!result.error)
        return result.value;
    errno = result.error;
    // LLVM's early exponent bounds return infinity or signed zero before
    // directed rounding. Keep the endpoint on the requested side instead.
    const auto sign = __builtin_signbit(result.value);
    const int mode = fegetround();
    if (mode == FE_TOWARDZERO || mode == (sign ? FE_UPWARD : FE_DOWNWARD)) {
        if (__builtin_isinf(result.value))
            return sign ? -std::numeric_limits<T>::max() : std::numeric_limits<T>::max();
    } else if (mode == (sign ? FE_DOWNWARD : FE_UPWARD) && result.value == 0) {
        return sign ? -std::numeric_limits<T>::denorm_min() : std::numeric_limits<T>::denorm_min();
    }
    return result.value;
}
} // namespace

extern "C" {
float strtof(const char *text, char **end) noexcept {
    return parse<float>(text, end);
}

double strtod(const char *text, char **end) noexcept {
    return parse<double>(text, end);
}

long double strtold(const char *text, char **end) noexcept {
    return parse<long double>(text, end);
}

double atof(const char *text) noexcept {
    return strtod(text, nullptr);
}
}
