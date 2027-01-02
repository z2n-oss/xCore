#pragma once

namespace xc::libc::ascii {
constexpr bool space(int c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

constexpr bool decimal(int c) {
    return c >= '0' && c <= '9';
}

constexpr bool letter(int c) {
    const int lower = c | ('a' ^ 'A');
    return lower >= 'a' && lower <= 'z';
}

constexpr unsigned digit(int c) {
    if (decimal(c))
        return c - '0';
    if (letter(c))
        return (c | ('a' ^ 'A')) - 'a' + 10;
    return 36;
}
} // namespace xc::libc::ascii
