#include <errno.h>
#include <stdlib.h>
#include <string.h>

namespace {
using Byte = unsigned char;

constexpr Byte byte(int value) {
    return static_cast<Byte>(value);
}

struct ByteSet {
    unsigned long words[4]{};

    explicit ByteSet(const char *set) {
        for (; *set; ++set)
            words[byte(*set) / 64] |= 1ul << (byte(*set) % 64);
    }

    [[nodiscard]] bool contains(Byte value) const {
        return (words[value / 64] >> (value % 64)) & 1;
    }
};

struct Cut {
    size_t start;
    size_t period;
};

// Compute a maximal suffix in each order for a critical factorization.
// Positions before the cut use zero-based lengths, so no negative index is needed.
Cut maximal_suffix(const char *s, size_t length, bool reverse) {
    size_t start = 0, next = 1, matched = 0, period = 1;
    while (next + matched < length) {
        const auto a = byte(s[start + matched]), b = byte(s[next + matched]);
        if (a == b) {
            if (++matched == period) {
                next += matched;
                matched = 0;
            }
        } else if ((a > b) != reverse) {
            next += matched + 1;
            matched = 0;
            period = next - start;
        } else {
            start = next++;
            matched = 0;
            period = 1;
        }
    }
    return {start, period};
}

const char *search(const char *s, const char *needle) {
    if (!*needle)
        return s;
    s = strchr(s, *needle);
    if (!s || !needle[1])
        return s;

    const auto length = strlen(needle);
    auto [cut, step] = maximal_suffix(needle, length, false);
    const auto other = maximal_suffix(needle, length, true);
    if (other.start > cut) {
        cut = other.start;
        step = other.period;
    }

    size_t overlap = 0;
    if (step <= length - cut && !memcmp(needle, needle + step, cut))
        overlap = length - step;
    else
        step = cut > length - cut ? cut : length - cut + 1;

    // Two-way search. Extend the known input only as far as this window.
    size_t known = 0, reusable = 0;
    for (;;) {
        while (known < length)
            if (!s[known++])
                return nullptr;
        size_t i = cut > reusable ? cut : reusable;
        while (i < length && s[i] == needle[i])
            ++i;
        if (i != length) {
            const size_t advance = i - cut + 1;
            s += advance;
            known -= advance;
            reusable = 0;
            continue;
        }
        i = cut;
        while (i > reusable && s[i - 1] == needle[i - 1])
            --i;
        if (i <= reusable)
            return s;
        s += step;
        known -= step;
        reusable = overlap;
    }
}

const char *message(int error) {
    switch (error) {
    case 0:
        return "Success";
    case EDOM:
        return "Domain error";
    case EILSEQ:
        return "Invalid byte sequence";
    case ERANGE:
        return "Result out of range";
    case EINVAL:
        return "Invalid argument";
    case ENOMEM:
        return "Cannot allocate memory";
    case EACCES:
        return "Permission denied";
    case ENOENT:
        return "No such file or directory";
    case EBUSY:
        return "Device or resource busy";
    case ETIMEDOUT:
        return "Timed out";
    case EPIPE:
        return "Broken pipe";
    case EAGAIN:
        return "Resource temporarily unavailable";
    case EFAULT:
        return "Bad address";
    case ECANCELED:
        return "Operation canceled";
    case EEXIST:
        return "File exists";
    case ENOEXEC:
        return "Exec format error";
    case EROFS:
        return "Read-only file system";
    case ENOTDIR:
        return "Not a directory";
    case EISDIR:
        return "Is a directory";
    case ENOTEMPTY:
        return "Directory not empty";
    case EOVERFLOW:
        return "Value too large";
    case ENOTSUP:
        return "Operation not supported";
    case EINTR:
        return "Interrupted system call";
    case ENODEV:
        return "No such device";
    case EIO:
        return "I/O error";
    case EBADF:
        return "Bad file descriptor";
    case ENOSYS:
        return "Function not implemented";
    case E2BIG:
        return "Argument list too long";
    case ENOSPC:
        return "No space left on device";
    case ESRCH:
        return "No such process";
    case EDEADLK:
        return "Resource deadlock avoided";
    case EPERM:
        return "Operation not permitted";
    case EMFILE:
        return "Too many open files";
    case ESPIPE:
        return "Illegal seek";
    case ENAMETOOLONG:
        return "File name too long";
    case ENOTTY:
        return "Inappropriate ioctl for device";
    case ESTALE:
        return "Stale handle";
    case EXDEV:
        return "Cross-device link";
    case ELOOP:
        return "Too many symbolic links";
    default:
        return nullptr;
    }
}
} // namespace

extern "C" {
char *strerror(int error) noexcept {
    const auto *text = message(error);
    return const_cast<char *>(text ? text : "Unknown error");
}

int strerror_r(int error, char *buffer, size_t size) noexcept {
    const auto *text = message(error);
    if (!text)
        return EINVAL;
    const auto length = strlen(text);
    if (size <= length)
        return ERANGE;
    memcpy(buffer, text, length + 1);
    return 0;
}

void *memchr(const void *data, int value, size_t size) noexcept {
    auto *s = static_cast<const Byte *>(data);
    for (size_t i = 0; i < size; ++i)
        if (s[i] == byte(value))
            return const_cast<Byte *>(s + i);
    return nullptr;
}

void *memccpy(void *dst, const void *src, int value, size_t size) noexcept {
    auto *out = static_cast<Byte *>(dst);
    auto *in = static_cast<const Byte *>(src);
    for (size_t i = 0; i < size; ++i) {
        out[i] = in[i];
        if (out[i] == byte(value))
            return out + i + 1;
    }
    return nullptr;
}

void *memset_explicit(void *dst, int value, size_t size) noexcept {
    memset(dst, value, size);
    asm volatile("" : : "r"(dst) : "memory");
    return dst;
}

size_t strlen(const char *s) noexcept {
    size_t length = 0;
    while (s[length])
        ++length;
    return length;
}

size_t strnlen(const char *s, size_t limit) noexcept {
    size_t length = 0;
    while (length < limit && s[length])
        ++length;
    return length;
}

char *strcpy(char *dst, const char *src) noexcept {
    auto *out = dst;
    while ((*out++ = *src++)) {
    }
    return dst;
}

char *strncpy(char *dst, const char *src, size_t limit) noexcept {
    const size_t length = strnlen(src, limit);
    memcpy(dst, src, length);
    memset(dst + length, 0, limit - length);
    return dst;
}

char *strcat(char *dst, const char *src) noexcept {
    strcpy(dst + strlen(dst), src);
    return dst;
}

char *strncat(char *dst, const char *src, size_t limit) noexcept {
    auto *out = dst + strlen(dst);
    const size_t length = strnlen(src, limit);
    memcpy(out, src, length);
    out[length] = 0;
    return dst;
}

char *strndup(const char *s, size_t limit) noexcept {
    const size_t length = strnlen(s, limit);
    auto *copy = static_cast<char *>(malloc(length + 1));
    if (copy) {
        memcpy(copy, s, length);
        copy[length] = 0;
    }
    return copy;
}

char *strdup(const char *s) noexcept {
    return strndup(s, __SIZE_MAX__);
}

int strncmp(const char *a, const char *b, size_t limit) noexcept {
    for (size_t i = 0; i < limit; ++i)
        if (!a[i] || a[i] != b[i])
            return byte(a[i]) - byte(b[i]);
    return 0;
}

int strcmp(const char *a, const char *b) noexcept {
    return strncmp(a, b, __SIZE_MAX__);
}

int strcoll(const char *a, const char *b) noexcept {
    return strcmp(a, b);
}

size_t strxfrm(char *dst, const char *src, size_t limit) noexcept {
    const auto length = strlen(src);
    if (limit)
        memcpy(dst, src, length < limit ? length + 1 : limit);
    return length;
}

char *strchr(const char *s, int value) noexcept {
    do {
        if (byte(*s) == byte(value))
            return const_cast<char *>(s);
    } while (*s++);
    return nullptr;
}

char *strrchr(const char *s, int value) noexcept {
    const char *last = nullptr;
    do {
        if (byte(*s) == byte(value))
            last = s;
    } while (*s++);
    return const_cast<char *>(last);
}

char *strstr(const char *s, const char *needle) noexcept {
    return const_cast<char *>(search(s, needle));
}

size_t strspn(const char *s, const char *accept) noexcept {
    const ByteSet set(accept);
    size_t i = 0;
    while (s[i] && set.contains(byte(s[i])))
        ++i;
    return i;
}

size_t strcspn(const char *s, const char *reject) noexcept {
    const ByteSet set(reject);
    size_t i = 0;
    while (s[i] && !set.contains(byte(s[i])))
        ++i;
    return i;
}

char *strpbrk(const char *s, const char *accept) noexcept {
    s += strcspn(s, accept);
    return *s ? const_cast<char *>(s) : nullptr;
}

char *strtok_r(char *s, const char *delim, char **state) noexcept {
    if (!s)
        s = *state;
    if (!s)
        return nullptr;
    s += strspn(s, delim);
    char *end = s + strcspn(s, delim);
    *state = nullptr;
    if (*end) {
        *end = 0;
        *state = end + 1;
    }
    return *s ? s : nullptr;
}

char *strtok(char *s, const char *delim) noexcept {
    static constinit thread_local char *state;
    return strtok_r(s, delim, &state);
}
}
