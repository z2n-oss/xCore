#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

extern "C" [[noreturn]] void __xc_assert_fail(const char *expression, const char *file, int line,
                                              const char *function) noexcept {
    fprintf(stderr, "%s:%d %s assertion failed: %s\n", file, line, function, expression);
    abort();
}
