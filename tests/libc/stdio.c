#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int bounded(char *dst, size_t size, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int result = vsnprintf(dst, size, format, args);
    va_end(args);
    return result;
}

int main(void) {
    char text[96];
    const char expected[] = "-00021/0x2a/abc/17/-9223372036854775808";
    int n = bounded(text, sizeof(text), "%+06d/%#x/%.*s/%zu/%lld", -21, 42u, 3, "abcdef",
                    (size_t)17, (long long)INT64_MIN);
    if (n != (int)sizeof(expected) - 1 || memcmp(text, expected, sizeof(expected)))
        return 1;
    if (snprintf(nullptr, 0, "%04u", 7u) != 4 || bounded(text, 5, "%*s%%", -6, "abc") != 7 ||
        memcmp(text, "abc ", 5))
        return 2;
    int end;
    if (bounded(text, sizeof(text), "A%cB%n", 0, &end) != 3 || end != 3 || memcmp(text, "A\0B", 4))
        return 3;
    if (bounded(text, sizeof(text), "%2147483648d", 1) != EOF || errno != EOVERFLOW)
        return 4;

    const char path[] = "/tmp/stdio-check";
    FILE *file = fopen(path, "w+b");
    if (!file || fprintf(file, "tag:%04x\n", 42u) != 9 || fputs("line\n", file) < 0 ||
        ftell(file) != 14)
        return 5;
    rewind(file);
    if (!fgets(text, sizeof(text), file) || memcmp(text, "tag:002a\n", 10))
        return 6;
    fpos_t saved;
    if (fgetpos(file, &saved) || getc(file) != 'l' || ungetc('X', file) != 'X' ||
        ftello(file) != 9 || fgetc(file) != 'X' || fseeko(file, -1, SEEK_CUR))
        return 7;
    if (fread(text, 2, 4, file) != 2 || memcmp(text, "line\n", 5) || !feof(file) || ferror(file))
        return 8;
    if (fsetpos(file, &saved) || feof(file) || fgetc(file) != 'l' || fflush(file) ||
        lseek(fileno(file), 0, SEEK_CUR) != 10)
        return 9;
    if (fseek(file, 0, SEEK_SET) || fprintf(file, "%0300d", 1) != 300 || fclose(file))
        return 10;

    int fd = open(path, O_RDWR);
    file = fdopen(fd, "a");
    if (!file || fseek(file, 0, SEEK_SET) || fputc('!', file) != '!' || fclose(file))
        return 11;
    if (fcntl(fd, F_GETFL) != -1 || errno != EBADF)
        return 12;
    fd = open(path, O_RDONLY);
    if (fd < 0 || fdopen(fd, "w") || errno != EINVAL)
        return 13;
    file = fdopen(fd, "r");
    char data[301];
    if (!file || fread(data, 1, sizeof(data), file) != sizeof(data) || data[0] != '0' ||
        data[299] != '1' || data[300] != '!')
        return 14;
    if (fwrite("x", 1, 1, file) || errno != EBADF || !ferror(file))
        return 15;
    clearerr(file);
    if (ferror(file) || fclose(file) || remove(path))
        return 16;
    if (fileno(stdout) != STDOUT_FILENO || printf("STDIO %s\n", "PASS") != 11)
        return 17;
    return 0;
}
