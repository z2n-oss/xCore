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

// Size includes the trailing zero. An empty buffer accepts no bytes.
struct Buffer {
    char *data;
    usize size;
};

namespace detail {
constexpr usize bounded_length(const char *s, usize limit) {
    usize n = 0;
    while (n < limit && s[n])
        ++n;
    return n;
}

// Keep only the radix in the type system so division uses a constant divisor.
template <unsigned Base> inline char *digits(char *end, u64 value, bool upper = false) {
    const char *alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do {
        *--end = alphabet[value % Base];
        value /= Base;
    } while (value);
    return end;
}
} // namespace detail

class TextWriter {
    Buffer buffer_;
    usize used_{};
    bool full_{};

    TextWriter &finish(usize count, bool omitted) {
        used_ += count;
        full_ |= omitted;
        if (buffer_.size)
            buffer_.data[used_] = 0;
        return *this;
    }

  public:
    explicit TextWriter(Buffer buffer) : buffer_(buffer) { clear(); }

    TextWriter(char *data, usize size) : TextWriter(Buffer{data, size}) {}

    template <usize N> explicit TextWriter(char (&storage)[N]) : TextWriter(storage, N) {}

    TextWriter(const TextWriter &) = delete;
    TextWriter &operator=(const TextWriter &) = delete;

    usize remaining() const { return buffer_.size ? buffer_.size - used_ - 1 : 0; }

    TextWriter &append(char c) {
        if (!remaining())
            full_ = true;
        else {
            buffer_.data[used_++] = c;
            buffer_.data[used_] = 0;
        }
        return *this;
    }

    TextWriter &append(const char *s) {
        if (!s)
            s = "(null)";
        return append(s, detail::bounded_length(s, remaining() + 1));
    }

    TextWriter &append(const char *s, usize count) {
        const auto n = min(count, remaining());
        if (n)
            __builtin_memmove(buffer_.data + used_, s, n);
        return finish(n, n != count);
    }

    TextWriter &fill(char c, usize count) {
        const auto n = min(count, remaining());
        if (n)
            __builtin_memset(buffer_.data + used_, c, n);
        return finish(n, n != count);
    }

    TextWriter &append(const TextWriter &text) {
        full_ |= text.truncated();
        return append(text.c_str(), text.size());
    }

    [[gnu::noinline]] TextWriter &decimal(u64 n) {
        char bytes[20];
        auto *end = bytes + sizeof(bytes);
        auto *start = detail::digits<10>(end, n);
        return append(start, end - start);
    }

    [[gnu::noinline]] TextWriter &hex(u64 n) {
        char bytes[16];
        auto *end = bytes + sizeof(bytes);
        auto *start = detail::digits<16>(end, n);
        return append("0x", 2).append(start, end - start);
    }

    const char *c_str() const { return buffer_.size ? buffer_.data : ""; }

    usize size() const { return used_; }

    bool truncated() const { return full_; }

    void clear() {
        used_ = 0;
        full_ = false;
        if (buffer_.size)
            buffer_.data[0] = 0;
    }
};

// Rebind the writer on copy. Only initialized bytes travel with the value.
template <usize N> class Text {
    static_assert(N > 0);
    char bytes_[N];
    TextWriter writer_{bytes_, N};

  public:
    Text() = default;

    Text(const Text &other) { writer_.append(other.writer_); }

    Text &operator=(const Text &other) {
        if (this != &other) {
            writer_.clear();
            writer_.append(other.writer_);
        }
        return *this;
    }

    operator TextWriter &() & { return writer_; }

    operator const TextWriter &() const & { return writer_; }

    TextWriter &append(char c) { return writer_.append(c); }

    TextWriter &append(const char *s) { return writer_.append(s); }

    TextWriter &append(const char *s, usize count) { return writer_.append(s, count); }

    TextWriter &decimal(u64 n) { return writer_.decimal(n); }

    TextWriter &hex(u64 n) { return writer_.hex(n); }

    const char *c_str() const { return writer_.c_str(); }

    usize size() const { return writer_.size(); }

    bool truncated() const { return writer_.truncated(); }

    void clear() { writer_.clear(); }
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
    case Status::loop:
        return "too many symbolic links";
    case Status::unavailable:
        return "service unavailable";
    case Status::unsupported:
        return "unsupported operation";
    }
    return "unknown status";
}
} // namespace xc
