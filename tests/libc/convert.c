#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>

static int compare(const void *a, const void *b) {
    return *(const unsigned char *)a - *(const unsigned char *)b;
}

static int search(void) {
    unsigned char rows[][3] = {{4, 1, 5}, {2, 3, 5}, {7, 1, 8}, {2, 1, 3}};
    const unsigned char (*base)[3] = rows;
    const unsigned char key = 4, missing = 5;
    static_assert(_Generic(bsearch(&key, rows, 4, 3, compare), void *: 1, default: 0));
    static_assert(_Generic(bsearch(&key, base, 4, 3, compare), const void *: 1, default: 0));
    qsort(rows, 4, sizeof(*rows), compare);
    for (size_t i = 0; i < 4; ++i) {
        if ((i && rows[i - 1][0] > rows[i][0]) || rows[i][0] + rows[i][1] != rows[i][2])
            return 1;
    }
    return bsearch(&key, base, 4, sizeof(*rows), compare) != rows[2] ||
           bsearch(&missing, rows, 4, sizeof(*rows), compare) ||
           (bsearch)(&key, rows, 0, sizeof(*rows), compare);
}

int main(void) {
    char *end;
    errno = EAGAIN;
    if (strtol(" \t-0b101;", &end, 0) != -5 || *end != ';' || errno != EAGAIN ||
        strtoul("0B101", nullptr, 2) != 5 || strtol("0778", &end, 0) != 63 || *end != '8')
        return 1;
    if (strtoll("0x!", &end, 16) || *end != 'x' || strtoull("0b2", &end, 0) || *end != 'b' ||
        strtol("az", &end, 36) != 395 || *end)
        return 2;
    const char empty[] = "\t+";
    if (strtol(empty, &end, 10) || end != empty || errno != EAGAIN)
        return 3;
    if (strtol(empty, &end, 1) || end != empty || errno != EINVAL)
        return 4;
    errno = 0;
    if (strtoimax("-9223372036854775808", &end, 10) != INTMAX_MIN || *end ||
        strtoumax("-18446744073709551615", &end, 10) != 1 || *end || errno)
        return 5;
    if (strtoll("-9223372036854775809000:", &end, 10) != INT64_MIN || *end != ':' ||
        errno != ERANGE)
        return 6;
    errno = 0;
    if (strtoull("-0x100000000000000000z", &end, 0) != UINT64_MAX || *end != 'z' || errno != ERANGE)
        return 7;
    if (atoi(" +12x") != 12 || atol("009") != 9 || atoll("-5") != -5 || imaxabs(-13) != 13 ||
        imaxdiv(-9, 4).rem != -1)
        return 8;
    if (!isspace('\v') || isblank('\n') || !isblank('\t') || !iscntrl(127) || isgraph(' ') ||
        !isprint(' ') || !ispunct('_') || isalnum('_') || !isdigit('0') || !isxdigit('F') ||
        isxdigit('g') || !isupper('A') || !islower('z') || isalpha(255) || tolower('A') != 'a' ||
        toupper('z') != 'Z' || toupper(-1) != -1)
        return 9;
    if (search())
        return 10;
    return 46;
}
