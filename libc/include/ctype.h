#pragma once
#include <xc/cdefs.h>

__XC_BEGIN_DECLS
int isalnum(int c) __XC_NOEXCEPT;
int isalpha(int c) __XC_NOEXCEPT;
int isblank(int c) __XC_NOEXCEPT;
int iscntrl(int c) __XC_NOEXCEPT;
int isdigit(int c) __XC_NOEXCEPT;
int isgraph(int c) __XC_NOEXCEPT;
int islower(int c) __XC_NOEXCEPT;
int isprint(int c) __XC_NOEXCEPT;
int ispunct(int c) __XC_NOEXCEPT;
int isspace(int c) __XC_NOEXCEPT;
int isupper(int c) __XC_NOEXCEPT;
int isxdigit(int c) __XC_NOEXCEPT;
int tolower(int c) __XC_NOEXCEPT;
int toupper(int c) __XC_NOEXCEPT;
__XC_END_DECLS
