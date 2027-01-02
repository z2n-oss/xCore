#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr))                                                                               \
            return 100 + __LINE__;                                                                 \
    } while (0)

int main(void) {
    char *end;
    const char empty[] = "  +.";
    errno = EDOM;
    CHECK(strtod(empty, &end) == 0 && end == empty && errno == EDOM);
    CHECK(strtod("  -1.25e+2x", &end) == -125 && *end == 'x' && errno == EDOM);
    CHECK(strtof("1e-z", &end) == 1 && *end == 'e' && errno == EDOM);
    CHECK(signbit(strtod("-0", nullptr)));
    CHECK(isinf(strtof("-infinity!", &end)) && *end == '!');
    CHECK(isnan(strtold("NaN(73);", &end)) && *end == ';');
    CHECK(strtold("0x1.0000000000000002p+0.", &end) == 1.0L + LDBL_EPSILON && *end == '.');
    CHECK(atof("123.75") == 123.75 && errno == EDOM);
    errno = 0;
    CHECK(strtof("0x1.fffffep127", nullptr) == FLT_MAX && !errno);
    CHECK(strtod("0x1.fffffffffffffp1023", nullptr) == DBL_MAX && !errno);
    CHECK(strtold("0x1.fffffffffffffffep16383", nullptr) == LDBL_MAX && !errno);
    CHECK(strtof("1e5000", nullptr) == INFINITY && errno == ERANGE);
    errno = 0;
    CHECK(strtod("-1e-5000", nullptr) == 0 && errno == ERANGE);
    errno = 0;
    CHECK(strtold("0x1p+16384", nullptr) == INFINITY && errno == ERANGE);
    CHECK(fegetround() == FE_TONEAREST && fesetround(7) && fegetround() == FE_TONEAREST);
    CHECK(strtof("0x1.000001p0", nullptr) == 1.0f);
    CHECK(!fesetround(FE_UPWARD) && fegetround() == FE_UPWARD);
    CHECK(strtof("0x1.000001p0", nullptr) == 1.0f + FLT_EPSILON);
    CHECK(strtod("-0x1.00000000000008p0", nullptr) == -1.0);
    CHECK(strtold("0x1.0000000000000001p0", nullptr) == 1.0L + LDBL_EPSILON);
    errno = 0;
    CHECK(strtod("1e-5000", nullptr) == DBL_TRUE_MIN && errno == ERANGE);
    CHECK(!fesetround(FE_DOWNWARD) && fegetround() == FE_DOWNWARD);
    CHECK(strtod("-0x1.00000000000008p0", nullptr) == -1.0 - DBL_EPSILON);
    CHECK(strtold("0x1.0000000000000001p0", nullptr) == 1.0L);
    CHECK(!fesetround(FE_TOWARDZERO) && fegetround() == FE_TOWARDZERO);
    errno = 0;
    CHECK(strtof("-1e5000", nullptr) == -FLT_MAX && errno == ERANGE);
    CHECK(!fesetround(FE_TONEAREST));
    CHECK(!fesetenv(FE_DFL_ENV) && !fetestexcept(FE_ALL_EXCEPT));
    fenv_t env;
    fexcept_t flags;
    CHECK(!feraiseexcept(FE_INVALID) && fetestexcept(FE_ALL_EXCEPT) == FE_INVALID);
    CHECK(!fegetexceptflag(&flags, FE_ALL_EXCEPT) && !feholdexcept(&env));
    CHECK(!fetestexcept(FE_ALL_EXCEPT) && !feraiseexcept(FE_OVERFLOW));
    CHECK(!feupdateenv(&env) && fetestexcept(FE_ALL_EXCEPT) == (FE_INVALID | FE_OVERFLOW));
    CHECK(!fesetexceptflag(&flags, FE_ALL_EXCEPT) && fetestexcept(FE_ALL_EXCEPT) == FE_INVALID);
    CHECK(!feraiseexcept(FE_OVERFLOW) && !fesetexceptflag(&flags, FE_UNDERFLOW));
    CHECK(fetestexcept(FE_ALL_EXCEPT) == (FE_OVERFLOW | FE_INVALID));
    CHECK(!feclearexcept(FE_ALL_EXCEPT) && !fetestexcept(FE_ALL_EXCEPT));

    char buffer[96];
    volatile size_t limit = 5;
    CHECK(snprintf(buffer, sizeof buffer, "%.0f %.0f %.2f %.2f", 2.5, 3.5, 1.125, 1.375) == 13);
    CHECK(!strcmp(buffer, "2 4 1.12 1.38"));
    CHECK(snprintf(buffer, sizeof buffer, "%+.1f %#.0f %07.2f", -0.0, 9.5, -1.5) == 16);
    CHECK(!strcmp(buffer, "-0.0 10. -001.50"));
    CHECK(snprintf(buffer, sizeof buffer, "%-6F|%06f", INFINITY, NAN) == 13);
    CHECK(!strcmp(buffer, "INF   |   nan"));
    CHECK(snprintf(buffer, sizeof buffer, "%.20Lf", 1.0L + LDBL_EPSILON) == 22);
    CHECK(!strcmp(buffer, "1.00000000000000000011"));
    CHECK(snprintf(buffer, limit, "%Lf", LDBL_MAX) == LDBL_MAX_10_EXP + 8 &&
          !strcmp(buffer, "1189"));
    CHECK(snprintf(buffer, limit, "%.18000Lf", LDBL_TRUE_MIN) == 18002 && !strcmp(buffer, "0.00"));
    CHECK(snprintf(nullptr, 0, "%.*f", INT_MAX - 2, 1.25) == INT_MAX);
    errno = 0;
    CHECK(snprintf(nullptr, 0, "%.*f", INT_MAX, 1.25) == -1 && errno == EOVERFLOW);
    CHECK(!fesetround(FE_UPWARD));
    CHECK(snprintf(buffer, sizeof buffer, "%.1f %.1f", 1.25, -1.25) == 8 &&
          !strcmp(buffer, "1.3 -1.2"));
    CHECK(!fesetround(FE_DOWNWARD));
    CHECK(snprintf(buffer, sizeof buffer, "%.1f %.1f", 1.25, -1.25) == 8 &&
          !strcmp(buffer, "1.2 -1.3"));
    CHECK(!fesetround(FE_TONEAREST));
    return 60;
}
