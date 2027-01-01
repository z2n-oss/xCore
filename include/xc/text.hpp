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

template <usize N> class Text {
    static_assert(N > 0);
    char bytes_[N]{};
    usize used_{};
    bool full_{};

    // Keep the conversion loop shared by the fields of a record.
    template <unsigned Base> [[gnu::noinline]] Text &digits(u64 value) {
        char buffer[Base == 10 ? 20 : 16];
        auto *end = buffer + sizeof(buffer);
        auto *start = end;
        do {
            *--start = "0123456789abcdef"[value % Base];
            value /= Base;
        } while (value);
        return append(start, end - start);
    }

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
        while (used_ < N - 1 && *s)
            bytes_[used_++] = *s++;
        bytes_[used_] = 0;
        full_ |= *s != 0;
        return *this;
    }

    Text &append(const char *s, usize count) {
        const auto n = min(count, N - 1 - used_);
        if (n)
            __builtin_memcpy(bytes_ + used_, s, n);
        used_ += n;
        bytes_[used_] = 0;
        full_ |= n != count;
        return *this;
    }

    Text &decimal(u64 n) { return digits<10>(n); }

    Text &hex(u64 n) {
        append("0x", 2);
        return digits<16>(n);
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
