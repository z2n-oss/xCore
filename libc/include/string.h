#pragma once
#include <stddef.h>
#include <xc/cdefs.h>

__XC_BEGIN_DECLS
void *memcpy(void *dst, const void *src, size_t bytes) __XC_NOEXCEPT;
void *memset(void *dst, int value, size_t bytes) __XC_NOEXCEPT;
void *memmove(void *dst, const void *src, size_t bytes) __XC_NOEXCEPT;
int memcmp(const void *left, const void *right, size_t bytes) __XC_NOEXCEPT;
__XC_END_DECLS
