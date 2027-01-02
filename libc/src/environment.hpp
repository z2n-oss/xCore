#pragma once
#include <string.h>
#include <unistd.h>

namespace xc::libc::env {
inline char *empty[] = {nullptr};

// putenv permits the caller to change the name in place. Always search
// the live vector, including when the application has replaced environ.
struct Name {
    const char *text;
    size_t length{};

    explicit Name(const char *input) : text(input) {
        if (text)
            while (text[length] && text[length] != '=')
                ++length;
    }

    bool valid() const { return length && !text[length]; }

    bool matches(const char *entry) const {
        return !strncmp(text, entry, length) && entry[length] == '=';
    }

    size_t find() const {
        size_t i{};
        while (environ && environ[i] && !matches(environ[i]))
            ++i;
        return i;
    }
};
} // namespace xc::libc::env
