#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if !__STDC_HOSTED__
#error Hosted C required
#endif

static char **saved;

static void final(void) {
    if (saved[1][0] == 'A')
        _Exit(42);
}

int main(int argc, char *argv[], char *envp[]) {
    if (argc != 3 || argv[argc] || memcmp(argv[0], "cmain", 6) || memcmp(argv[1], "alpha", 6) ||
        memcmp(argv[2], "beta", 5))
        return 1;
    if (!envp || envp != environ || *envp || getenv("PATH") || errno)
        return 2;
    saved = argv;
    argv[1][0] = 'A';
    if (atexit(final))
        return 3;
    unsigned char *p = calloc(7, 5);
    if (!p || (uintptr_t)p % _Alignof(max_align_t))
        return 4;
    for (size_t i = 0; i < 35; ++i)
        if (p[i])
            return 5;
    p[0] = 27;
    p[34] = 29;
    p = realloc(p, 6000);
    if (!p || p[0] != 27 || p[34] != 29)
        return 6;
    volatile size_t large = SIZE_MAX;
    if (realloc(p, large) || errno != ENOMEM || p[34] != 29)
        return 7;
    free(p);
    errno = 0;
    if (calloc(large, 2) || errno != ENOMEM)
        return 8;
    p = aligned_alloc(8192, 16384);
    if (!p || (uintptr_t)p % 8192)
        return 9;
    p[16383] = 30;
    p = realloc(p, 65536);
    if (!p || p[16383] != 30)
        return 10;
    free(p);
    return 0;
}
