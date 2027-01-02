#pragma once
#include <stddef.h>
#if defined(_DEFAULT_SOURCE) || defined(_GNU_SOURCE) || defined(_BSD_SOURCE)
#include <strings.h>
#endif
#include <xc/cdefs.h>

__XC_BEGIN_DECLS
void *memcpy(void *dst, const void *src, size_t bytes) __XC_NOEXCEPT;
void *memset(void *dst, int value, size_t bytes) __XC_NOEXCEPT;
void *memmove(void *dst, const void *src, size_t bytes) __XC_NOEXCEPT;
int memcmp(const void *left, const void *right, size_t bytes) __XC_NOEXCEPT;
void *memchr(const void *data, int byte, size_t bytes) __XC_NOEXCEPT;
void *memset_explicit(void *dst, int byte, size_t size) __XC_NOEXCEPT;
void *memccpy(void *dst, const void *src, int byte, size_t bytes) __XC_NOEXCEPT;
size_t strlen(const char *s) __XC_NOEXCEPT;
size_t strnlen(const char *s, size_t limit) __XC_NOEXCEPT;
char *strcpy(char *dst, const char *src) __XC_NOEXCEPT;
char *strncpy(char *dst, const char *src, size_t limit) __XC_NOEXCEPT;
char *strcat(char *dst, const char *src) __XC_NOEXCEPT;
char *strncat(char *dst, const char *src, size_t limit) __XC_NOEXCEPT;
char *strdup(const char *s) __XC_NOEXCEPT;
char *strndup(const char *s, size_t limit) __XC_NOEXCEPT;
int strcmp(const char *left, const char *right) __XC_NOEXCEPT;
int strncmp(const char *left, const char *right, size_t limit) __XC_NOEXCEPT;
int strcoll(const char *left, const char *right) __XC_NOEXCEPT;
size_t strxfrm(char *dst, const char *src, size_t limit) __XC_NOEXCEPT;
char *strchr(const char *s, int byte) __XC_NOEXCEPT;
char *strrchr(const char *s, int byte) __XC_NOEXCEPT;
char *strstr(const char *s, const char *needle) __XC_NOEXCEPT;
size_t strspn(const char *s, const char *accept) __XC_NOEXCEPT;
size_t strcspn(const char *s, const char *reject) __XC_NOEXCEPT;
char *strpbrk(const char *s, const char *accept) __XC_NOEXCEPT;
char *strtok_r(char *s, const char *delim, char **state) __XC_NOEXCEPT;
char *strtok(char *s, const char *delim) __XC_NOEXCEPT;
char *strerror(int error) __XC_NOEXCEPT;
int strerror_r(int error, char *buffer, size_t size) __XC_NOEXCEPT;
__XC_END_DECLS

#if !defined(__cplusplus) && __STDC_VERSION__ >= 202311L
// The conditional expression preserves const even for an array argument.
#define __XC_SEARCH(fn, T, s, ...)                                                                 \
    _Generic((1 ? (s) : (void *)(s)),                                                              \
        const void *: (const T *)(fn)((s), __VA_ARGS__),                                           \
        default: (fn)((s), __VA_ARGS__))
#define memchr(s, c, n) __XC_SEARCH(memchr, void, s, c, n)
#define strchr(s, c) __XC_SEARCH(strchr, char, s, c)
#define strrchr(s, c) __XC_SEARCH(strrchr, char, s, c)
#define strstr(s, n) __XC_SEARCH(strstr, char, s, n)
#define strpbrk(s, a) __XC_SEARCH(strpbrk, char, s, a)
#endif
