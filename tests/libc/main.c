#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if !__STDC_HOSTED__
#error Hosted C required
#endif

static char **saved;

static int strings(const char *input) {
    static_assert(_Generic(strchr(input, 'a'), const char *: 1, default: 0));
    static_assert(_Generic(memchr(input, 0, 1), const void *: 1, default: 0));
    char buf[32];
    static_assert(_Generic(strstr(buf, "a"), char *: 1, default: 0));
    if (memccpy(buf, input, 'p', 5) != buf + 3 || memcmp(buf, "alp", 3))
        return 1;
    memset_explicit(buf, 0xff, sizeof(buf));
    strncpy(buf, input, 8);
    if (buf[7] || !buf[8] || strnlen(buf, 3) != 3 || strcmp("\xff", "z") <= 0)
        return 2;
    strncat(buf, ",alphabet", 6);
    if (strstr(buf, "ha,al") != buf + 3 || strrchr(buf, 'a') != buf + 10 ||
        strspn(buf, "phal") != 5 || strpbrk(buf, ",:") != buf + 5)
        return 3;
    char *copy = strndup(buf, 9);
    if (!copy || strcmp(strtok(copy, ","), input) || strcmp(strtok(nullptr, ","), "alp") ||
        strtok(nullptr, ","))
        return 4;
    free(copy);
    errno = EAGAIN;
    return strerror_r(ENOMEM, buf, sizeof(buf)) || strcmp(buf, "Cannot allocate memory") ||
           strcmp(buf, strerror(ENOMEM)) || strerror_r(EINVAL, buf, 4) != ERANGE ||
           strerror_r(-1, buf, sizeof(buf)) != EINVAL || errno != EAGAIN;
}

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
    struct timespec now, before, after;
    const struct timespec invalid = {0, 1000000000};
    const struct timespec delay = {0, 1000000};
    if (clock_gettime(CLOCK_MONOTONIC, &before) || timespec_get(&now, TIME_UTC) != TIME_UTC ||
        now.tv_sec <= 0 || now.tv_nsec < 0 || now.tv_nsec >= 1000000000 ||
        time(nullptr) < now.tv_sec)
        return 11;
    if (clock_settime(CLOCK_REALTIME, &now) != -1 || errno != EPERM ||
        nanosleep(&invalid, nullptr) != -1 || errno != EINVAL || clock_gettime(-1, &now) != -1 ||
        errno != EINVAL)
        return 12;
    if (timespec_getres(&now, TIME_UTC) != TIME_UTC || (!now.tv_sec && !now.tv_nsec) ||
        nanosleep(&delay, nullptr) || clock_gettime(CLOCK_MONOTONIC, &after) ||
        (after.tv_sec - before.tv_sec) * 1000000000 + after.tv_nsec - before.tv_nsec <
            delay.tv_nsec)
        return 13;
    if (strings(argv[1]))
        return 14;
    errno = 0;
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
