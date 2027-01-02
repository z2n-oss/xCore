#pragma once
#include <xc/text.hpp>
#include <type_traits>

namespace xc {
namespace detail {
enum class Kind : u8 {
    end,
    string,
    character,
    boolean,
    signed_number,
    unsigned_number,
    pointer,
    invalid
};

template <class T> consteval Kind kind() {
    if constexpr (std::is_same_v<T, const char *> || std::is_same_v<T, char *>)
        return Kind::string;
    else if constexpr (std::is_same_v<T, char>)
        return Kind::character;
    else if constexpr (std::is_same_v<T, bool>)
        return Kind::boolean;
    else if constexpr (std::is_same_v<T, void *> || std::is_same_v<T, const void *> ||
                       std::is_same_v<T, decltype(nullptr)>)
        return Kind::pointer;
    else if constexpr (std::is_integral_v<T> && sizeof(T) <= sizeof(u64))
        return std::is_signed_v<T> ? Kind::signed_number : Kind::unsigned_number;
    return Kind::invalid;
}

// One literal run followed by one argument. The last run has no argument.
struct Field {
    u16 offset{}, length{}, width{}, precision{UINT16_MAX};
    Kind type{};
    char mode{}, fill{' '}, align{}, sign{};
    bool escaped{}, alternate{}, zero{};
};

consteval bool check(Field &f) {
    if (f.type == Kind::invalid)
        return false;
    const bool flags = f.sign || f.alternate || f.zero;
    const bool precise = f.precision != UINT16_MAX;
    if (f.type == Kind::string || (f.type == Kind::boolean && (!f.mode || f.mode == 's'))) {
        if (flags || (f.mode && f.mode != 's') || (precise && f.type != Kind::string))
            return false;
        f.mode = 's';
    } else if (f.type == Kind::character && (!f.mode || f.mode == 'c')) {
        if (flags || precise)
            return false;
        f.mode = 'c';
    } else if (f.type == Kind::pointer) {
        if (f.sign || f.alternate || precise || (f.mode && f.mode != 'p' && f.mode != 'P'))
            return false;
        f.mode = f.mode == 'P' ? 'X' : 'x';
        f.alternate = true;
    } else {
        if (!f.mode)
            f.mode = 'd';
        if (precise || (f.mode != 'd' && f.mode != 'x' && f.mode != 'X' && f.mode != 'o' &&
                        f.mode != 'b' && f.mode != 'B'))
            return false;
    }
    if (f.align)
        f.zero = false;
    else
        f.align = f.mode == 's' || f.mode == 'c' ? '<' : '>';
    return true;
}

consteval bool parse(const char *text, usize size, const Kind *types, Field *fields) {
    if (size > UINT16_MAX || text[size])
        return false;
    usize pos = 0;
    auto take = [&](char c) {
        if (pos == size || text[pos] != c)
            return false;
        ++pos;
        return true;
    };
    auto number = [&](u16 &result) {
        const auto start = pos;
        unsigned value = 0;
        while (pos < size && text[pos] >= '0' && text[pos] <= '9') {
            value = value * 10 + (text[pos++] - '0');
            if (value > UINT16_MAX)
                return false;
        }
        result = value;
        return pos != start;
    };
    auto alignment = [](char c) { return c == '<' || c == '>' || c == '^'; };
    for (;;) {
        auto &f = *fields++;
        f.offset = pos;
        while (pos < size) {
            const auto ch = text[pos];
            if (ch == '{' || ch == '}') {
                if (text[pos + 1] != ch)
                    break;
                ++pos;
                f.escaped = true;
            }
            ++pos;
        }
        f.length = pos - f.offset;
        f.type = *types++;
        if (f.type == Kind::end)
            return pos == size;
        if (!take('{'))
            return false;
        if (take(':')) {
            if (pos + 1 < size && alignment(text[pos + 1]) && text[pos] != '{' && text[pos] != '}')
                f.fill = text[pos++];
            if (alignment(text[pos]))
                f.align = text[pos++];
            if (take('+') || take('-') || take(' '))
                f.sign = text[pos - 1];
            f.alternate = take('#');
            f.zero = take('0');
            if (text[pos] >= '0' && text[pos] <= '9' && (text[pos] == '0' || !number(f.width)))
                return false;
            if (take('.') && (!number(f.precision) || f.precision == UINT16_MAX))
                return false;
            if (pos < size && text[pos] != '}') {
                f.mode = text[pos++];
                if (!f.mode)
                    return false;
            }
        }
        if (!take('}') || !check(f))
            return false;
    }
}

// The checked plan identifies the active member of each word.
union Argument {
    u64 bits;
    const char *text;

    Argument(const char *s) : text(s ? s : "(null)") {}

    Argument(decltype(nullptr)) : bits(0) {}

    Argument(const void *p) : bits(reinterpret_cast<usize>(p)) {}

    Argument(u64 n) : bits(n) {}
};

struct Item {
    const char *data;
    usize size;
    usize prefix{};
};

inline void padded(TextWriter &out, const Field &field, Item item) {
    const auto pad = field.width - item.size;
    if (field.zero) {
        out.append(item.data, item.prefix)
            .fill('0', pad)
            .append(item.data + item.prefix, item.size - item.prefix);
        return;
    }
    const auto left = field.align == '<' ? 0 : field.align == '^' ? pad / 2 : pad;
    if (left)
        out.fill(field.fill, left);
    out.append(item.data, item.size);
    if (left != pad)
        out.fill(field.fill, pad - left);
}

inline Item integer(const Field &field, u64 value, char *end) {
    const bool negative =
        (field.type == Kind::signed_number || field.type == Kind::character) && i64(value) < 0;
    if (negative)
        value = 0 - value;
    // Prepend both prefix and sign in the same scratch as the magnitude.
    char *magnitude;
    switch (field.mode) {
    case 'd':
        magnitude = digits<10>(end, value);
        break;
    case 'o':
        magnitude = digits<8>(end, value);
        break;
    case 'b':
    case 'B':
        magnitude = digits<2>(end, value);
        break;
    default:
        magnitude = digits<16>(end, value, field.mode == 'X');
    }
    auto *first = magnitude;
    if (field.alternate && field.mode != 'd' && (field.mode != 'o' || value)) {
        if (field.mode != 'o')
            *--first = field.mode;
        *--first = '0';
    }
    if (negative)
        *--first = '-';
    else if (field.sign == '+' || field.sign == ' ')
        *--first = field.sign;
    return {first, usize(end - first), usize(magnitude - first)};
}

inline void literal(TextWriter &out, const char *pattern, const Field &field) {
    auto *start = pattern + field.offset;
    auto *end = start + field.length;
    if (field.escaped) {
        for (auto *p = start; p != end; ++p) {
            if (*p == '{' || *p == '}') {
                out.append(start, p - start);
                start = ++p;
            }
        }
    }
    out.append(start, end - start);
}

inline void render(TextWriter &out, const char *pattern, const Field *fields,
                   const Argument *values) {
    for (;; ++fields, ++values) {
        const auto &field = *fields;
        literal(out, pattern, field);
        if (field.type == Kind::end || out.truncated())
            return;
        char bytes[3 + 64];
        Item item;
        if (field.mode == 's') {
            const char *s = field.type == Kind::string ? values->text
                            : values->bits             ? "true"
                                                       : "false";
            const auto bound = max(out.remaining() + 1, field.width);
            const auto limit = field.precision == UINT16_MAX ? bound : min(bound, field.precision);
            item = {s, bounded_length(s, limit)};
        } else if (field.mode == 'c') {
            bytes[0] = char(values->bits);
            item = {bytes, 1};
        } else
            item = integer(field, values->bits, bytes + sizeof(bytes));

        if (item.size < field.width)
            padded(out, field, item);
        else
            out.append(item.data, item.size);
    }
}
} // namespace detail

template <class... Args> class CheckedFormat {
    const char *text_;
    detail::Field fields_[sizeof...(Args) + 1]{};

    static constexpr detail::Kind kinds[]{detail::kind<Args>()..., detail::Kind::end};

  public:
    template <usize N> consteval CheckedFormat(const char (&text)[N]) : text_(text) {
        if (!detail::parse(text, N - 1, kinds, fields_))
            __builtin_trap();
    }

    template <usize N> static consteval bool valid(const char (&text)[N]) {
        detail::Field fields[sizeof...(Args) + 1]{};
        return detail::parse(text, N - 1, kinds, fields);
    }

    TextWriter &write(TextWriter &out, Args... values) const {
        if constexpr (sizeof...(Args)) {
            const detail::Argument words[]{values...};
            detail::render(out, text_, fields_, words);
        } else
            detail::literal(out, text_, fields_[0]);
        return out;
    }
};

template <class... Args> using FormatString = CheckedFormat<std::type_identity_t<Args>...>;

template <class... Args>
TextWriter &format_to(TextWriter &out, const FormatString<Args...> &pattern, Args... values) {
    return pattern.write(out, values...);
}

template <class... Args> Text<256> format(const FormatString<Args...> &pattern, Args... values) {
    Text<256> out;
    format_to(out, pattern, values...);
    return out;
}
} // namespace xc
