#pragma once
#include <xc/abi.hpp>

namespace xc {
constexpr usize length(const char *text) {
    usize n = 0;
    while (text[n])
        ++n;
    return n;
}

constexpr bool equal(const char *a, const char *b) {
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

constexpr bool copy_string(char *out, usize capacity, const char *source) {
    if (!capacity)
        return false;
    usize i = 0;
    while (i + 1 < capacity && source[i]) {
        out[i] = source[i];
        ++i;
    }
    out[i] = 0;
    return !source[i];
}

inline char *skip_spaces(char *text) {
    while (*text == ' ' || *text == '\t')
        ++text;
    return text;
}

inline char *word(char *&cursor) {
    auto *start = skip_spaces(cursor);
    cursor = start;
    while (*cursor && *cursor != ' ' && *cursor != '\t')
        ++cursor;
    if (*cursor)
        *cursor++ = 0;
    cursor = skip_spaces(cursor);
    return start;
}

inline bool number(const char *text, u64 &value) {
    if (!*text)
        return false;
    u64 n = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9')
            return false;
        const auto digit = u64(*text - '0');
        if (n > (~u64{} - digit) / 10)
            return false;
        n = n * 10 + digit;
    }
    value = n;
    return true;
}

template <usize N> class Text {
    char bytes_[N]{};
    usize used_{};
    bool full_{};

  public:
    Text &append(char c) {
        if (used_ + 1 >= N)
            full_ = true;
        else {
            bytes_[used_++] = c;
            bytes_[used_] = 0;
        }
        return *this;
    }

    Text &append(const char *s) {
        while (*s)
            append(*s++);
        return *this;
    }

    Text &decimal(u64 n) {
        if (n >= 10)
            decimal(n / 10);
        return append(char('0' + n % 10));
    }

    Text &hex(u64 n) {
        if (n >= 16)
            hex(n / 16);
        else
            append("0x");
        return append("0123456789abcdef"[n % 16]);
    }

    const char *c_str() const { return bytes_; }

    usize size() const { return used_; }

    bool truncated() const { return full_; }

    void clear() {
        used_ = 0;
        full_ = false;
        bytes_[0] = 0;
    }
};

constexpr const char *describe(Status status) {
    switch (status) {
    case Status::ok:
        return "ok";
    case Status::invalid:
        return "invalid argument";
    case Status::denied:
        return "permission denied";
    case Status::missing:
        return "not found";
    case Status::busy:
        return "queue full";
    case Status::timeout:
        return "timed out";
    case Status::peer_closed:
        return "service disconnected";
    case Status::no_memory:
        return "out of memory";
    case Status::limit:
        return "resource limit";
    case Status::fault:
        return "fault";
    case Status::cancelled:
        return "cancelled";
    case Status::conflict:
        return "already exists or state changed";
    case Status::bad_image:
        return "invalid executable";
    case Status::read_only:
        return "read-only";
    case Status::not_directory:
        return "not a directory";
    case Status::is_directory:
        return "is a directory";
    case Status::not_empty:
        return "directory not empty";
    case Status::too_large:
        return "too large";
    case Status::interrupted:
        return "management interrupted, query status";
    case Status::unavailable:
        return "service unavailable";
    case Status::unsupported:
        return "unsupported operation";
    }
    return "unknown status";
}
} // namespace xc
