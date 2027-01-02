#pragma once
#include <stddef.h>
#include <xc/cdefs.h>

__XC_BEGIN_DECLS
int strcasecmp(const char *left, const char *right) __XC_NOEXCEPT;
int strncasecmp(const char *left, const char *right, size_t count) __XC_NOEXCEPT;
int ffs(int value) __XC_NOEXCEPT;
__XC_END_DECLS
