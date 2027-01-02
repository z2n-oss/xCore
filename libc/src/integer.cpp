#include <stdlib.h>

extern "C" {
div_t div(int a, int b) noexcept {
    return {a / b, a % b};
}

ldiv_t ldiv(long a, long b) noexcept {
    return {a / b, a % b};
}

lldiv_t lldiv(long long a, long long b) noexcept {
    return {a / b, a % b};
}

int abs(int n) noexcept {
    return n < 0 ? -n : n;
}

long labs(long n) noexcept {
    return n < 0 ? -n : n;
}

long long llabs(long long n) noexcept {
    return n < 0 ? -n : n;
}
}
