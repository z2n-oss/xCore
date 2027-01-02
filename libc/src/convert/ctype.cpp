#include "ascii.hpp"
#include <ctype.h>
#include <strings.h>

using namespace xc::libc;
extern "C" {
int isalnum(int c) noexcept {
    return ascii::decimal(c) || ascii::letter(c);
}

int isalpha(int c) noexcept {
    return ascii::letter(c);
}

int isblank(int c) noexcept {
    return c == ' ' || c == '\t';
}

int iscntrl(int c) noexcept {
    return (c >= 0 && c < ' ') || c == 127;
}

int isdigit(int c) noexcept {
    return ascii::decimal(c);
}

int isgraph(int c) noexcept {
    return c > ' ' && c <= '~';
}

int islower(int c) noexcept {
    return c >= 'a' && c <= 'z';
}

int isprint(int c) noexcept {
    return c >= ' ' && c <= '~';
}

int ispunct(int c) noexcept {
    return isgraph(c) && !isalnum(c);
}

int isspace(int c) noexcept {
    return ascii::space(c);
}

int isupper(int c) noexcept {
    return c >= 'A' && c <= 'Z';
}

int isxdigit(int c) noexcept {
    return ascii::digit(c) < 16;
}

int tolower(int c) noexcept {
    return isupper(c) ? c + ('a' - 'A') : c;
}

int toupper(int c) noexcept {
    return islower(c) ? c - ('a' - 'A') : c;
}

int strncasecmp(const char *left, const char *right, size_t count) noexcept {
    while (count--) {
        const auto a = tolower(static_cast<unsigned char>(*left++));
        const auto b = tolower(static_cast<unsigned char>(*right++));
        if (!a || a != b)
            return a - b;
    }
    return 0;
}

int strcasecmp(const char *left, const char *right) noexcept {
    return strncasecmp(left, right, ~size_t{});
}

int ffs(int value) noexcept {
    return __builtin_ffs(value);
}
}
