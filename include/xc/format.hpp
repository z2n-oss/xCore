#pragma once
#include <xc/text.hpp>
#include <type_traits>

namespace xc {
// The literal is a template argument. Field validation and splitting
// finish before code generation, including in freestanding debug builds.
template <usize N> struct Format {
    char text[N];

    consteval Format(const char (&value)[N]) {
        for (usize i = 0; i < N; ++i)
            text[i] = value[i];
    }
};

namespace detail {
enum class Conversion : u8 { literal, string, character, unsigned_number, signed_number, hex };

struct Field {
    u32 offset, length;
    Conversion conversion;
};

template <Format Pattern, class... Args> consteval auto parse_format() {
    static_assert(sizeof(Pattern.text) <= ~u32{});

    struct Plan {
        Field fields[sizeof...(Args) + 1]{};
        bool valid{};
    } plan;

    u32 pos = 0, index = 0;
    auto next = [&] {
        const auto start = pos;
        while (Pattern.text[pos] && Pattern.text[pos] != '{' && Pattern.text[pos] != '}')
            ++pos;
        return Field{start, pos - start, Conversion::literal};
    };
    auto take = [&](char c) {
        if (Pattern.text[pos] != c)
            return false;
        ++pos;
        return true;
    };
    auto field = [&]<class T>() {
        auto &part = plan.fields[index++];
        part = next();
        if (!take('{'))
            return false;
        if constexpr (std::is_same_v<T, char *> || std::is_same_v<T, const char *>)
            part.conversion = Conversion::string;
        else if constexpr (std::is_same_v<T, char>)
            part.conversion = Conversion::character;
        else if constexpr (!std::is_integral_v<T> || std::is_same_v<T, bool> ||
                           sizeof(T) > sizeof(u64))
            return false;
        else if constexpr (std::is_signed_v<T>)
            part.conversion = Conversion::signed_number;
        else if (take(':')) {
            part.conversion = Conversion::hex;
            return take('#') && take('x') && take('}');
        } else
            part.conversion = Conversion::unsigned_number;
        return take('}');
    };
    if ((field.template operator()<Args>() && ...)) {
        plan.fields[index] = next();
        plan.valid = pos + 1 == sizeof(Pattern.text);
    }
    return plan;
}

// One word per field. The plan selects the active member and the
// conversion. Share one writer across the different format strings.
union Argument {
    u64 bits;
    const char *text;

    Argument(const char *s) : text(s ? s : "(null)") {}

    Argument(u64 n) : bits(n) {}
};

template <usize N>
void render(Text<N> &out, const char *pattern, const Field *fields, const Argument *values) {
    for (usize i = 0;; ++i) {
        const auto field = fields[i];
        out.append(pattern + field.offset, field.length);
        switch (field.conversion) {
        case Conversion::literal:
            return;
        case Conversion::string:
            out.append(values[i].text);
            break;
        case Conversion::character:
            out.append(char(values[i].bits));
            break;
        case Conversion::unsigned_number:
            out.decimal(values[i].bits);
            break;
        case Conversion::signed_number: {
            const auto n = values[i].bits;
            if (i64(n) < 0)
                out.append('-').decimal(0 - n);
            else
                out.decimal(n);
            break;
        }
        case Conversion::hex:
            out.hex(values[i].bits);
            break;
        }
    }
}
} // namespace detail

template <Format Pattern, usize N, class... Args>
    requires(detail::parse_format<Pattern, Args...>().valid)
Text<N> &format_to(Text<N> &out, Args... values) {
    static constexpr auto plan = detail::parse_format<Pattern, Args...>();
    if constexpr (sizeof...(Args)) {
        const detail::Argument words[]{values...};
        detail::render(out, Pattern.text, plan.fields, words);
    } else
        out.append(Pattern.text, sizeof(Pattern.text) - 1);
    return out;
}
} // namespace xc
