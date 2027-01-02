#include "stream.hpp"
#include "../error.hpp"
#include <xc/memory.hpp>
#include <xc/text.hpp>
#include <fcntl.h>
#include <new>
#include <stdlib.h>
#include <unistd.h>

namespace {
using xc::libc::fail;

constinit FILE input{STDIN_FILENO, O_RDONLY};
constinit FILE output{STDOUT_FILENO, O_WRONLY};
constinit FILE diagnostic{STDERR_FILENO, O_WRONLY};

int parse_mode(const char *mode) {
    int flags;
    switch (*mode++) {
    case 'r':
        flags = O_RDONLY;
        break;
    case 'w':
        flags = O_WRONLY | O_CREAT | O_TRUNC;
        break;
    case 'a':
        flags = O_WRONLY | O_CREAT | O_APPEND;
        break;
    default:
        return fail(EINVAL);
    }
    bool binary = false;
    for (; *mode; ++mode) {
        if (*mode == 'b' && !binary)
            binary = true;
        else if (*mode == '+' && (flags & O_ACCMODE) != O_RDWR)
            flags = (flags & ~O_ACCMODE) | O_RDWR;
        else if (*mode == 'x' && (flags & O_TRUNC) && !(flags & O_EXCL))
            flags |= O_EXCL;
        else
            return fail(EINVAL);
    }
    return flags;
}

size_t extent(FILE *stream, size_t size, size_t count) {
    size_t bytes;
    if (__builtin_mul_overflow(size, count, &bytes)) {
        stream->error = true;
        errno = EOVERFLOW;
        return 0;
    }
    return bytes;
}
} // namespace

int XcFile::seek(off_t offset, int whence) {
    if (whence == SEEK_CUR && __builtin_sub_overflow(offset, off_t(pending()), &offset))
        return fail(EOVERFLOW);
    if (lseek(fd, offset, whence) < 0)
        return -1;
    first = end = 0;
    pushed = EOF;
    eof = false;
    return 0;
}

size_t XcFile::receive(void *buffer, size_t n) {
    if (access == O_WRONLY || fd < 0) {
        error = true;
        errno = EBADF;
        return 0;
    }
    auto *bytes = static_cast<unsigned char *>(buffer);
    size_t done{};
    if (n && pushed != EOF) {
        bytes[done++] = pushed;
        pushed = EOF;
    }
    while (done < n && !eof) {
        if (first < end) {
            const auto copied = xc::min(end - first, n - done);
            memcpy(bytes + done, input + first, copied);
            first += copied;
            done += copied;
            continue;
        }
        const bool direct = n - done >= sizeof(input);
        const auto received =
            direct ? read(fd, bytes + done, n - done) : read(fd, input, sizeof(input));
        if (received < 0) {
            error = true;
            break;
        }
        if (!received) {
            eof = true;
            break;
        }
        if (direct)
            done += received;
        else {
            first = 0;
            end = received;
        }
    }
    return done;
}

int XcFile::next() {
    unsigned char byte;
    return receive(&byte, 1) == 1 ? byte : EOF;
}

size_t XcFile::send(const void *buffer, size_t n) {
    if (access == O_RDONLY || fd < 0) {
        error = true;
        errno = EBADF;
        return 0;
    }
    if (pending() && seek(0, SEEK_CUR)) {
        error = true;
        return 0;
    }
    size_t done{};
    while (done < n) {
        const auto written = write(fd, static_cast<const char *>(buffer) + done, n - done);
        if (written <= 0) {
            if (!written)
                errno = EIO;
            error = true;
            break;
        }
        done += written;
    }
    return done;
}

extern "C" {
FILE *const stdin = &input;
FILE *const stdout = &output;
FILE *const stderr = &diagnostic;

FILE *fopen(const char *path, const char *mode) {
    const int flags = parse_mode(mode);
    if (flags < 0)
        return nullptr;
    // Allocate before opening. Failure must not truncate an existing file.
    xc::UniqueResource<void *, free> storage{malloc(sizeof(FILE))};
    if (!storage)
        return nullptr;
    const int fd = open(path, flags, 0666);
    if (fd < 0)
        return nullptr;
    return new (storage.release()) FILE(fd, flags & O_ACCMODE);
}

FILE *fdopen(int fd, const char *mode) {
    const int flags = parse_mode(mode);
    if (flags < 0)
        return nullptr;
    const int current = fcntl(fd, F_GETFL);
    if (current < 0)
        return nullptr;
    const auto access = flags & O_ACCMODE;
    if ((flags & O_EXCL) || ((current & O_ACCMODE) != O_RDWR && (current & O_ACCMODE) != access)) {
        errno = EINVAL;
        return nullptr;
    }
    xc::UniqueResource<void *, free> storage{malloc(sizeof(FILE))};
    if (!storage)
        return nullptr;
    if ((flags & O_APPEND) && !(current & O_APPEND) && fcntl(fd, F_SETFL, current | O_APPEND) < 0)
        return nullptr;
    return new (storage.release()) FILE(fd, access);
}

int fileno(FILE *stream) {
    xc::LockGuard guard(stream->lock);
    return stream->fd < 0 ? fail(EBADF) : stream->fd;
}

int fclose(FILE *stream) {
    int result;
    {
        xc::LockGuard guard(stream->lock);
        result = close(stream->fd);
        stream->fd = -1;
    }
    if (stream != stdin && stream != stdout && stream != stderr) {
        stream->~XcFile();
        free(stream);
    }
    return result;
}

int fflush(FILE *stream) {
    if (!stream)
        return 0; // No stream retains output after an operation.
    xc::LockGuard guard(stream->lock);
    if (stream->fd < 0)
        return fail(EBADF);
    return stream->pending() ? stream->seek(0, SEEK_CUR) : 0;
}

size_t fread(void *buffer, size_t size, size_t count, FILE *stream) {
    xc::LockGuard guard(stream->lock);
    const auto bytes = extent(stream, size, count);
    return bytes ? stream->receive(buffer, bytes) / size : 0;
}

size_t fwrite(const void *buffer, size_t size, size_t count, FILE *stream) {
    xc::LockGuard guard(stream->lock);
    const auto bytes = extent(stream, size, count);
    return bytes ? stream->send(buffer, bytes) / size : 0;
}

int fgetc(FILE *stream) {
    xc::LockGuard guard(stream->lock);
    return stream->next();
}

int getc(FILE *stream) {
    return fgetc(stream);
}

int getchar() {
    return fgetc(stdin);
}

int ungetc(int c, FILE *stream) {
    xc::LockGuard guard(stream->lock);
    if (c == EOF || stream->access == O_WRONLY || stream->pushed != EOF)
        return EOF;
    stream->eof = false;
    stream->pushed = static_cast<unsigned char>(c);
    return stream->pushed;
}

char *fgets(char *buffer, int capacity, FILE *stream) {
    if (capacity <= 0) {
        errno = EINVAL;
        return nullptr;
    }
    xc::LockGuard guard(stream->lock);
    int used = 0;
    while (used < capacity - 1) {
        const auto c = stream->next();
        if (c == EOF) {
            if (!used || !stream->eof)
                return nullptr;
            break;
        }
        buffer[used++] = char(c);
        if (c == '\n')
            break;
    }
    buffer[used] = 0;
    return buffer;
}

int fputc(int c, FILE *stream) {
    xc::LockGuard guard(stream->lock);
    const auto byte = static_cast<unsigned char>(c);
    return stream->send(&byte, 1) == 1 ? byte : EOF;
}

int putc(int c, FILE *stream) {
    return fputc(c, stream);
}

int putchar(int c) {
    return fputc(c, stdout);
}

int fputs(const char *text, FILE *stream) {
    xc::LockGuard guard(stream->lock);
    const auto n = xc::length(text);
    return stream->send(text, n) == n ? 0 : EOF;
}

int puts(const char *text) {
    xc::LockGuard guard(stdout->lock);
    const auto n = xc::length(text);
    return stdout->send(text, n) == n && stdout->send("\n", 1) == 1 ? 0 : EOF;
}

int fseeko(FILE *stream, off_t offset, int whence) {
    xc::LockGuard guard(stream->lock);
    return stream->seek(offset, whence);
}

int fseek(FILE *stream, long offset, int whence) {
    return fseeko(stream, offset, whence);
}

off_t ftello(FILE *stream) {
    xc::LockGuard guard(stream->lock);
    auto offset = lseek(stream->fd, 0, SEEK_CUR);
    if (offset < 0)
        return -1;
    const auto unread = off_t(stream->pending());
    return offset < unread ? fail(EINVAL) : offset - unread;
}

long ftell(FILE *stream) {
    return ftello(stream);
}

int fgetpos(FILE *stream, fpos_t *position) {
    const auto offset = ftello(stream);
    if (offset < 0)
        return -1;
    *position = offset;
    return 0;
}

int fsetpos(FILE *stream, const fpos_t *position) {
    return fseeko(stream, *position, SEEK_SET);
}

void rewind(FILE *stream) {
    xc::LockGuard guard(stream->lock);
    stream->seek(0, SEEK_SET);
    stream->error = false;
}

void clearerr(FILE *stream) {
    xc::LockGuard guard(stream->lock);
    stream->eof = false;
    stream->error = false;
}

int feof(FILE *stream) {
    xc::LockGuard guard(stream->lock);
    return stream->eof;
}

int ferror(FILE *stream) {
    xc::LockGuard guard(stream->lock);
    return stream->error;
}
}
