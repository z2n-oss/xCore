#include <limits.h>
#include <locale.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static int conventions(void) {
    const struct lconv *c = localeconv();
    if (strcmp(c->decimal_point, ".") || *c->thousands_sep || *c->grouping || *c->int_curr_symbol ||
        *c->currency_symbol || *c->mon_decimal_point || *c->mon_thousands_sep || *c->mon_grouping ||
        *c->positive_sign || *c->negative_sign)
        return 1;
    const char absent[] = {c->int_frac_digits,    c->frac_digits,       c->p_cs_precedes,
                           c->p_sep_by_space,     c->n_cs_precedes,     c->n_sep_by_space,
                           c->p_sign_posn,        c->n_sign_posn,       c->int_p_cs_precedes,
                           c->int_p_sep_by_space, c->int_n_cs_precedes, c->int_n_sep_by_space,
                           c->int_p_sign_posn,    c->int_n_sign_posn};
    for (size_t i = 0; i < sizeof(absent); ++i)
        if (absent[i] != CHAR_MAX)
            return 2;
    return 0;
}

static int environment(void) {
    static char *bindings[] = {"LC_ALL=POSIX", "LC_MESSAGES=bad", "LANG=C", nullptr};
    environ = bindings;
    if (!setlocale(LC_ALL, ""))
        return 1;
    bindings[0] = "LC_ALL=";
    if (setlocale(LC_ALL, "") || setlocale(LC_MESSAGES, "") || !setlocale(LC_NUMERIC, ""))
        return 2;
    bindings[1] = "LC_TIME=POSIX";
    bindings[2] = "LANG=bad";
    if (!setlocale(LC_TIME, "") || setlocale(LC_CTYPE, "") || !setlocale(LC_CTYPE, "C"))
        return 3;
    bindings[2] = "LANG=";
    return !setlocale(LC_ALL, "");
}

int main(void) {
    const int categories[] = {LC_ALL,     LC_COLLATE, LC_CTYPE,   LC_MONETARY,
                              LC_NUMERIC, LC_TIME,    LC_MESSAGES};
    for (size_t i = 0; i < sizeof(categories) / sizeof(*categories); ++i) {
        const int c = categories[i];
        if (strcmp(setlocale(c, nullptr), "C") || !setlocale(c, "POSIX") ||
            setlocale(c, "x-invalid") || strcmp(setlocale(c, nullptr), "C"))
            return 1;
    }
    if (setlocale(-1, nullptr) || setlocale(INT_MAX, "C"))
        return 4;
    char **original = environ;
    const int result = environment();
    environ = original;
    if (result || conventions())
        return 2;
    const char a[2] = {'A', 'b'}, b[2] = {'a', 'B'};
    if (strcasecmp("Hello", "HELLO") || strcasecmp("\xff", "z") <= 0 || strncasecmp(a, b, 2) ||
        strncasecmp("a", "b", 0) || strncasecmp("a", "ab", 2) >= 0 || ffs(0) || ffs(6) != 2 ||
        ffs(INT_MIN) != (int)(sizeof(int) * CHAR_BIT))
        return 3;
    return 48;
}
