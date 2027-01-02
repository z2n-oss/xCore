#include "names.hpp"
#include <xc/memory.hpp>
#include <xc/text.hpp>

namespace services::fat32::media {
namespace {
constexpr u8 positions[] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};

constexpr char upper(char c) {
    return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
}

constexpr bool allowed(u32 c) {
    if (c < 32 || c == 0xffff || c == 0xfffe || (c >= 0xd800 && c <= 0xdfff))
        return false;
    for (char forbidden : "\"*/:<>?\\|")
        if (c == u32(forbidden))
            return false;
    return true;
}

constexpr bool short_character(char c) {
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
        return true;
    for (char extra : "$%'-_@~`!(){}^#&")
        if (c == extra)
            return true;
    return false;
}

char *utf8(char *out, u32 c) {
    if (c < 128) {
        *out++ = char(c);
    } else {
        if (c < 0x800) {
            *out++ = char(0xc0 | c >> 6);
        } else {
            if (c < 0x10000) {
                *out++ = char(0xe0 | c >> 12);
            } else {
                *out++ = char(0xf0 | c >> 18);
                *out++ = char(0x80 | ((c >> 12) & 63));
            }
            *out++ = char(0x80 | ((c >> 6) & 63));
        }
        *out++ = char(0x80 | (c & 63));
    }
    return out;
}
} // namespace

bool Component::matches(const char *name) const {
    for (usize i = 0; i < length; ++i)
        if (upper(text[i]) != upper(name[i]))
            return false;
    return !name[length];
}

Result<usize> Component::encode(u16 *units) const {
    if (!length || text[length - 1] == '.' || text[length - 1] == ' ')
        return std::unexpected(Status::invalid);
    usize count = 0;
    for (usize i = 0; i < length;) {
        u32 c = u8(text[i++]);
        if (c >= 0x80) {
            if (c < 0xc2 || c > 0xf4)
                return std::unexpected(Status::invalid);
            const unsigned n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
            if (length - i < n)
                return std::unexpected(Status::invalid);
            c &= 0x3f >> n;
            for (unsigned j = 0; j < n; ++j) {
                const u8 b = text[i++];
                if ((b & 0xc0) != 0x80)
                    return std::unexpected(Status::invalid);
                c = (c << 6) | (b & 63);
            }
            if ((n == 2 && c < 0x800) || (n == 3 && c < 0x10000) || c > 0x10ffff)
                return std::unexpected(Status::invalid);
        }
        if (!allowed(c))
            return std::unexpected(Status::invalid);
        if (count + 1 + (c > 0xffff) > 255)
            return std::unexpected(Status::too_large);
        if (c > 0xffff) {
            c -= 0x10000;
            if (units)
                units[count] = u16(0xd800 + (c >> 10));
            ++count;
            c = 0xdc00 + (c & 1023);
        }
        if (units)
            units[count] = u16(c);
        ++count;
    }
    return count;
}

bool Component::alias(ShortName &out, u32 suffix) const {
    memset(out, ' ', sizeof(out));
    usize dot = length;
    while (dot && text[dot - 1] != '.')
        --dot;
    const usize end = dot ? dot - 1 : length;
    char decimal[10];
    const auto *digits = xc::detail::digits<10>(decimal + sizeof(decimal), suffix);
    const usize reserved = suffix ? 1 + (decimal + sizeof(decimal) - digits) : 0;
    if (reserved >= 8)
        return false;
    usize used = 0;
    for (usize i = 0; i < end; ++i) {
        const char c = upper(text[i]);
        if (!suffix && (c != text[i] || !short_character(c) || used == 8))
            return false;
        if (c == ' ' || c == '.' || (u8(c) & 0xc0) == 0x80)
            continue;
        if (used < 8 - reserved)
            out[used++] = short_character(c) ? c : '_';
    }
    if (!used) {
        if (!suffix)
            return false;
        out[used++] = '_';
    }
    if (suffix) {
        out[used++] = '~';
        memcpy(out + used, digits, reserved - 1);
    }
    if (dot) {
        used = 8;
        for (usize i = dot; i < length; ++i) {
            const char c = upper(text[i]);
            if (!suffix && (c != text[i] || !short_character(c) || used == 11))
                return false;
            if (c == ' ' || (u8(c) & 0xc0) == 0x80)
                continue;
            if (used < 11)
                out[used++] = short_character(c) ? c : '_';
        }
    }
    return true;
}

u8 checksum(const u8 *entry) {
    u8 value{};
    for (usize i = 0; i < sizeof(ShortName); ++i)
        value = u8((value >> 1) + ((value & 1) << 7) + entry[i]);
    return value;
}

void short_name(const u8 *entry, char *out) {
    for (unsigned i = 0; i < 11; ++i) {
        char c = char(entry[i]);
        if (c == ' ')
            continue;
        if (i == 8)
            *out++ = '.';
        if (c >= 'A' && c <= 'Z' && (entry[12] & (i < 8 ? 8 : 16)))
            c = char(c - 'A' + 'a');
        *out++ = c;
    }
    *out = 0;
}

void long_slot(u8 *entry, const LongUnits &name, usize length, u8 index, u8 sum) {
    const auto first = (index - 1) * units_per_slot;
    entry[0] = index | (first + units_per_slot >= length ? 0x40 : 0);
    entry[11] = 0x0f;
    entry[12] = 0;
    entry[13] = sum;
    store16(entry + 26, 0);
    for (usize i = 0; i < units_per_slot; ++i) {
        const auto pos = first + i;
        store16(entry + positions[i], pos < length ? name[pos] : pos == length ? 0 : 0xffff);
    }
}

void LongName::consume(const u8 *entry) {
    const auto index = u8(entry[0] & ~0x40);
    if (entry[0] & 0x40) {
        expected = slots = index;
        sum = entry[13];
    }
    if (!index || index > max_long_slots || index != expected || sum != entry[13] || entry[12] ||
        load16(entry + 26)) {
        expected = slots = 0;
        return;
    }
    --expected;
    for (usize i = 0; i < units_per_slot; ++i)
        units[expected * units_per_slot + i] = load16(entry + positions[i]);
}

bool LongName::decode(const u8 *short_entry, char *name) const {
    if (!slots || expected || checksum(short_entry) != sum)
        return false;
    const usize total = slots * units_per_slot;
    auto *out = name;
    for (usize i = 0; i < total; ++i) {
        u32 c = units[i];
        if (!c) {
            if (i == 0 || i <= total - units_per_slot)
                return false;
            while (++i < total)
                if (units[i] != 0xffff)
                    return false;
            break;
        }
        if (c >= 0xd800 && c <= 0xdbff) {
            if (++i == total || units[i] < 0xdc00 || units[i] > 0xdfff)
                return false;
            c = 0x10000 + ((c - 0xd800) << 10) + units[i] - 0xdc00;
        }
        if (i >= 255 || !allowed(c))
            return false;
        out = utf8(out, c);
    }
    *out = 0;
    return out != name && out[-1] != '.' && out[-1] != ' ';
}
} // namespace services::fat32::media
