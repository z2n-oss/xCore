#include "stream.hpp"
#include "../error.hpp"
#ifdef __XC_LLVM_RUNTIMES
#include "../fixed.hpp"
#endif
#include <xc/text.hpp>
#include <limits.h>
#include <string.h>
#include <type_traits>

namespace {
using namespace xc;

// Only delivery depends on the destination. A snprintf-only client must
// link without any descriptor or stream operations.
struct MemoryOutput {
    TextWriter writer;

    bool append(const char *data, usize size) {
        writer.append(data, size);
        return true;
    }

    bool repeat(char byte, usize size) {
        writer.fill(byte, size);
        return true;
    }

    bool flush() const { return true; }
};

struct StreamOutput {
    FILE &stream;
    TextWriter writer;

    bool flush() {
        if (writer.size()) {
            if (stream.send(writer.c_str(), writer.size()) != writer.size())
                return false;
            writer.clear();
        }
        return true;
    }

    bool append(const char *data, usize size) {
        if (size > writer.remaining() && !flush())
            return false;
        if (size >= BUFSIZ)
            return stream.send(data, size) == size;
        writer.append(data, size);
        return true;
    }

    bool repeat(char byte, usize size) {
        while (size) {
            if (!writer.remaining() && !flush())
                return false;
            const auto part = min(writer.remaining(), size);
            writer.fill(byte, part);
            size -= part;
        }
        return true;
    }
};

enum class Length { normal, byte, half, word, double_word, maximum, size, difference };

struct Spec {
    bool left{}, alternate{}, zero{}, extended{};
    char sign{}, type{};
    int width{}, precision{-1};
    Length length{};

    int parse(const char *&s, va_list &args) {
        auto take = [&](char c) {
            if (*s != c)
                return false;
            ++s;
            return true;
        };
        for (;;) {
            if (take('-'))
                left = true;
            else if (take('+'))
                sign = '+';
            else if (take(' '))
                sign = sign ? sign : ' ';
            else if (take('#'))
                alternate = true;
            else if (take('0'))
                zero = true;
            else
                break;
        }
        auto number = [&](int &result) {
            if (take('*')) {
                result = va_arg(args, int);
                return true;
            }
            result = 0;
            while (*s >= '0' && *s <= '9') {
                const int digit = *s++ - '0';
                if (result > (INT_MAX - digit) / 10)
                    return false;
                result = result * 10 + digit;
            }
            return true;
        };
        if (!number(width) || width == INT_MIN)
            return EOVERFLOW;
        if (width < 0) {
            width = -width;
            left = true;
        }
        if (take('.') && !number(precision))
            return EOVERFLOW;
        if (take('h'))
            length = take('h') ? Length::byte : Length::half;
        else if (take('l'))
            length = take('l') ? Length::double_word : Length::word;
        else if (take('j'))
            length = Length::maximum;
        else if (take('z'))
            length = Length::size;
        else if (take('t'))
            length = Length::difference;
        else if (take('L'))
            extended = true;
        if (!*s)
            return EINVAL;
        type = *s++;
        if (extended && type != 'f' && type != 'F')
            return ENOTSUP;
        if ((type == 'c' || type == 's' || type == 'p') && length != Length::normal)
            return ENOTSUP;
        return 0;
    }
};

// Only variadic access depends on the exact C type. Narrow values
// undergo integer promotion, while %n always takes the original pointer.
template <class T> u64 argument(char type, va_list &args, int written) {
    if (type == 'n') {
        *va_arg(args, T *) = T(written);
        return 0;
    }
    using Unsigned = std::make_unsigned_t<T>;
    const bool signed_value = type == 'i' || type == 'd';
    if constexpr (sizeof(T) < sizeof(int)) {
        const int n = va_arg(args, int);
        return signed_value ? T(n) : Unsigned(n);
    } else {
        if (signed_value)
            return va_arg(args, T);
        return va_arg(args, Unsigned);
    }
}

u64 fetch(const Spec &spec, va_list &args, int written) {
    switch (spec.length) {
    case Length::byte:
        return argument<signed char>(spec.type, args, written);
    case Length::half:
        return argument<short>(spec.type, args, written);
    case Length::word:
        return argument<long>(spec.type, args, written);
    case Length::double_word:
        return argument<long long>(spec.type, args, written);
    case Length::maximum:
        return argument<intmax_t>(spec.type, args, written);
    case Length::size:
        return argument<ssize_t>(spec.type, args, written);
    case Length::difference:
        return argument<ptrdiff_t>(spec.type, args, written);
    case Length::normal:
        return argument<int>(spec.type, args, written);
    }
    __builtin_unreachable();
}

// One input token. The scratch holds the largest 64-bit binary magnitude.
// Width and precision need no scratch even when the caller only wants a count.
struct Piece {
    char bytes[64], prefix[2];
    const char *data{};
    usize count{}, leading{}, zeros{}, before{}, after{};

    int next(const char *&pattern, va_list &args, int written, Spec &spec);

    void pad(const Spec &spec, bool numeric, usize tail = 0) {
        const auto size = leading + zeros + count + tail;
        if (usize(spec.width) <= size)
            return;
        const auto padding = spec.width - size;
        if (spec.left)
            after = padding;
        else if (numeric && spec.zero)
            zeros += padding;
        else
            before = padding;
    }
};

int Piece::next(const char *&pattern, va_list &args, int written, Spec &spec) {
    if (*pattern != '%') {
        data = pattern;
        do {
            ++pattern;
        } while (*pattern && *pattern != '%');
        count = pattern - data;
        return 0;
    }
    ++pattern;
    if (*pattern == '%') {
        data = pattern++;
        count = 1;
        return 0;
    }
    if (const auto error = spec.parse(pattern, args))
        return error;
    const char type = spec.type;
#ifdef __XC_LLVM_RUNTIMES
    if (type == 'f' || type == 'F')
        return spec.length == Length::normal || spec.length == Length::word ? 0 : ENOTSUP;
#endif
    if (type == 'n') {
        (void)fetch(spec, args, written);
        return 0;
    }
    if (type == 's') {
        data = va_arg(args, const char *);
        if (!data)
            data = "(null)";
        const auto limit = spec.precision < 0 ? usize(INT_MAX) + 1 : usize(spec.precision);
        count = detail::bounded_length(data, limit);
    } else if (type == 'c') {
        data = bytes;
        bytes[0] = char(va_arg(args, int));
        count = 1;
    } else {
        const bool decimal = type == 'd' || type == 'i';
        const bool hex = type == 'x' || type == 'X';
        const bool binary = type == 'b' || type == 'B';
        const bool pointer = type == 'p';
        if (!decimal && !hex && !binary && !pointer && type != 'u' && type != 'o') {
            return ENOTSUP;
        }
        auto value = pointer ? reinterpret_cast<uintptr_t>(va_arg(args, void *))
                             : fetch(spec, args, written);
        if (decimal && i64(value) < 0) {
            value = 0 - value;
            prefix[leading++] = '-';
        } else if (decimal && spec.sign)
            prefix[leading++] = spec.sign;
        if (pointer || (spec.alternate && value && (hex || binary))) {
            prefix[leading++] = '0';
            prefix[leading++] = pointer ? 'x' : type;
        }
        auto *end = bytes + sizeof(bytes);
        if (!value && !spec.precision && !pointer)
            data = end;
        else if (hex || pointer)
            data = detail::digits<16>(end, value, type == 'X');
        else if (binary)
            data = detail::digits<2>(end, value);
        else if (type == 'o')
            data = detail::digits<8>(end, value);
        else
            data = detail::digits<10>(end, value);
        count = end - data;
        if (spec.precision > int(count))
            zeros = spec.precision - count;
        if (type == 'o' && spec.alternate && (!count || value) && !zeros)
            zeros = 1;
    }
    pad(spec, type != 'c' && type != 's' && spec.precision < 0);
    return 0;
}

template <class Output> int emit(Output &out, const Piece &piece, int &written, usize tail = 0) {
    const auto total =
        piece.before + piece.leading + piece.zeros + piece.count + tail + piece.after;
    if (total > usize(INT_MAX - written))
        return libc::fail(EOVERFLOW);
    if ((piece.before && !out.repeat(' ', piece.before)) ||
        (piece.leading && !out.append(piece.prefix, piece.leading)) ||
        (piece.zeros && !out.repeat('0', piece.zeros)) ||
        (piece.count && !out.append(piece.data, piece.count)) || (tail && !out.repeat('0', tail)) ||
        (piece.after && !out.repeat(' ', piece.after)))
        return EOF;
    written += int(total);
    return 0;
}

#ifdef __XC_LLVM_RUNTIMES
// Keep the exact-digit buffer off the common integer and text path.
template <class T, class Output>
[[gnu::noinline]] int fixed(Output &out, const Spec &spec, va_list &args, int &written) {
    const auto value = va_arg(args, T);
    libc::Fixed number(value, spec.precision < 0 ? 6 : spec.precision, spec.alternate,
                       spec.type == 'F');
    Piece piece;
    if (__builtin_signbit(value))
        piece.prefix[piece.leading++] = '-';
    else if (spec.sign)
        piece.prefix[piece.leading++] = spec.sign;
    piece.data = number.data;
    piece.count = number.size;
    piece.pad(spec, __builtin_isfinite(value), number.zeros);
    return emit(out, piece, written, number.zeros);
}
#endif

template <class Output> int render(Output &out, const char *pattern, va_list input) {
    va_list args;
    va_copy(args, input);
    ScopeExit cleanup{[&] { va_end(args); }};
    int written = 0;
    while (*pattern) {
        Piece piece;
        Spec spec;
        if (const auto error = piece.next(pattern, args, written, spec))
            return libc::fail(error);
#ifdef __XC_LLVM_RUNTIMES
        if (spec.type == 'f' || spec.type == 'F') {
            const int result = spec.extended ? fixed<long double>(out, spec, args, written)
                                             : fixed<double>(out, spec, args, written);
            if (result)
                return result;
            continue;
        }
#endif
        if (emit(out, piece, written))
            return EOF;
    }
    return out.flush() ? written : EOF;
}
} // namespace

extern "C" {
int vsnprintf(char *buffer, size_t size, const char *format, va_list args) {
    MemoryOutput out{xc::TextWriter(buffer, size)};
    return render(out, format, args);
}

int snprintf(char *buffer, size_t size, const char *format, ...) {
    va_list args;
    va_start(args, format);
    const auto result = vsnprintf(buffer, size, format, args);
    va_end(args);
    return result;
}

int vsprintf(char *buffer, const char *format, va_list args) {
    return vsnprintf(buffer, size_t(INT_MAX) + 1, format, args);
}

int sprintf(char *buffer, const char *format, ...) {
    va_list args;
    va_start(args, format);
    const auto result = vsprintf(buffer, format, args);
    va_end(args);
    return result;
}

int vfprintf(FILE *stream, const char *format, va_list args) {
    xc::LockGuard guard(stream->lock);
    char scratch[BUFSIZ + 1];
    StreamOutput out{*stream, xc::TextWriter(scratch)};
    return render(out, format, args);
}

int fprintf(FILE *stream, const char *format, ...) {
    va_list args;
    va_start(args, format);
    const auto result = vfprintf(stream, format, args);
    va_end(args);
    return result;
}

void perror(const char *message) {
    const int saved = errno;
    const auto *reason = strerror(saved);
    if (message && *message)
        fprintf(stderr, "%s: %s\n", message, reason);
    else
        fprintf(stderr, "%s\n", reason);
    errno = saved;
}

int vprintf(const char *format, va_list args) {
    return vfprintf(stdout, format, args);
}

int printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const auto result = vprintf(format, args);
    va_end(args);
    return result;
}
}
