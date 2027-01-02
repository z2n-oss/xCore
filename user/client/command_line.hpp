#pragma once
#include <charconv>
#include <xc/text.hpp>
#include <xc/result.hpp>

namespace cli {
using namespace xc;

inline bool space(char c) {
    return c == ' ' || c == '\t';
}

// Keep tokens in the caller's mutable storage. Quotes enclose a whole
// operand. No expansion or escape processing is implicit in a launch.
inline Result<const char *> next_word(char *&cursor) {
    if (!*cursor)
        return std::unexpected(Status::invalid);
    if (*cursor != '"')
        return xc::word(cursor);
    auto *start = ++cursor;
    while (*cursor && *cursor != '"')
        ++cursor;
    if (!*cursor || (cursor[1] && !space(cursor[1])))
        return std::unexpected(Status::invalid);
    *cursor++ = 0;
    cursor = skip_spaces(cursor);
    return start;
}

inline Result<u16> mode(const char *start, u16 allowed) {
    const auto *end = start + length(start);
    u16 value;
    const auto [next, error] = std::from_chars(start, end, value, 8);
    if (error != std::errc{} || next != end || (value & ~allowed))
        return std::unexpected(Status::invalid);
    return value;
}
} // namespace cli
