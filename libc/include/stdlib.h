#pragma once
#include <stddef.h>
#include <xc/cdefs.h>

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1

__XC_BEGIN_DECLS

typedef struct {
    int quot, rem;
} div_t;

typedef struct {
    long quot, rem;
} ldiv_t;

typedef struct {
    long long quot, rem;
} lldiv_t;

void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *));
void *bsearch(const void *key, const void *base, size_t count, size_t size,
              int (*compare)(const void *, const void *));

div_t div(int numerator, int denominator) __XC_NOEXCEPT;
ldiv_t ldiv(long numerator, long denominator) __XC_NOEXCEPT;
lldiv_t lldiv(long long numerator, long long denominator) __XC_NOEXCEPT;
int abs(int n) __XC_NOEXCEPT;
long labs(long n) __XC_NOEXCEPT;
long long llabs(long long n) __XC_NOEXCEPT;

#ifdef __XC_LLVM_RUNTIMES
float strtof(const char *text, char **end) __XC_NOEXCEPT;
double strtod(const char *text, char **end) __XC_NOEXCEPT;
long double strtold(const char *text, char **end) __XC_NOEXCEPT;
double atof(const char *text) __XC_NOEXCEPT;
#endif

int atoi(const char *text) __XC_NOEXCEPT;
long atol(const char *text) __XC_NOEXCEPT;
long long atoll(const char *text) __XC_NOEXCEPT;
long strtol(const char *text, char **end, int base) __XC_NOEXCEPT;
unsigned long strtoul(const char *text, char **end, int base) __XC_NOEXCEPT;
long long strtoll(const char *text, char **end, int base) __XC_NOEXCEPT;
unsigned long long strtoull(const char *text, char **end, int base) __XC_NOEXCEPT;

void *malloc(size_t size) __XC_NOEXCEPT;
void *calloc(size_t count, size_t size) __XC_NOEXCEPT;
void *realloc(void *pointer, size_t size) __XC_NOEXCEPT;
void *aligned_alloc(size_t alignment, size_t size) __XC_NOEXCEPT;
int posix_memalign(void **output, size_t alignment, size_t size) __XC_NOEXCEPT;
void free(void *pointer) __XC_NOEXCEPT;

int atexit(void (*callback)(void)) __XC_NOEXCEPT;
__XC_NORETURN void exit(int status) __XC_NOEXCEPT;
__XC_NORETURN void _Exit(int status) __XC_NOEXCEPT;
__XC_NORETURN void abort(void) __XC_NOEXCEPT;
char *getenv(const char *name) __XC_NOEXCEPT;
int setenv(const char *name, const char *value, int overwrite) __XC_NOEXCEPT;
int unsetenv(const char *name) __XC_NOEXCEPT;
int putenv(char *entry) __XC_NOEXCEPT;
int clearenv(void) __XC_NOEXCEPT; // xCore extension
__XC_END_DECLS

#if !defined(__cplusplus) && __STDC_VERSION__ >= 202311L
// The conditional expression converts the base to a void pointer while
// retaining the pointed-to qualifiers. Its operands remain unevaluated.
#define bsearch(key, base, count, size, compare)                                                   \
    ((typeof(1 ? (base) : (void *)(base)))(bsearch)((key), (base), (count), (size), (compare)))
#endif
