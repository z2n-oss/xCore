#include <limits.h>
#include <locale.h>
#include <stdlib.h>
#include <string.h>

namespace {
// The C interfaces return borrowed, application-read-only objects.
// C and POSIX denote the same locale, so no category needs mutable state.
char canonical[] = "C";
char point[] = ".";
char empty[] = "";
constinit lconv conventions{
    .decimal_point = point,
    .thousands_sep = empty,
    .grouping = empty,
    .int_curr_symbol = empty,
    .currency_symbol = empty,
    .mon_decimal_point = empty,
    .mon_thousands_sep = empty,
    .mon_grouping = empty,
    .positive_sign = empty,
    .negative_sign = empty,
    .int_frac_digits = CHAR_MAX,
    .frac_digits = CHAR_MAX,
    .p_cs_precedes = CHAR_MAX,
    .p_sep_by_space = CHAR_MAX,
    .n_cs_precedes = CHAR_MAX,
    .n_sep_by_space = CHAR_MAX,
    .p_sign_posn = CHAR_MAX,
    .n_sign_posn = CHAR_MAX,
    .int_p_cs_precedes = CHAR_MAX,
    .int_p_sep_by_space = CHAR_MAX,
    .int_n_cs_precedes = CHAR_MAX,
    .int_n_sep_by_space = CHAR_MAX,
    .int_p_sign_posn = CHAR_MAX,
    .int_n_sign_posn = CHAR_MAX,
};

bool supported(const char *name) {
    return !strcmp(name, canonical) || !strcmp(name, "POSIX");
}

bool from_environment(int category) {
    if (const auto *all = getenv("LC_ALL"); all && *all)
        return supported(all);
    constexpr const char *names[] = {"LC_COLLATE", "LC_CTYPE", "LC_MONETARY",
                                     "LC_NUMERIC", "LC_TIME",  "LC_MESSAGES"};
    const auto *fallback = getenv("LANG");
    for (int i = LC_COLLATE; i <= LC_MESSAGES; ++i) {
        if (category != LC_ALL && category != i)
            continue;
        const auto *name = getenv(names[i - LC_COLLATE]);
        if (!name || !*name)
            name = fallback;
        if (name && *name && !supported(name))
            return false;
    }
    return true;
}
} // namespace

extern "C" char *setlocale(int category, const char *locale) noexcept {
    if (category < LC_ALL || category > LC_MESSAGES)
        return nullptr;
    if (!locale)
        return canonical;
    const bool valid = *locale ? supported(locale) : from_environment(category);
    return valid ? canonical : nullptr;
}

extern "C" lconv *localeconv() noexcept {
    return &conventions;
}
