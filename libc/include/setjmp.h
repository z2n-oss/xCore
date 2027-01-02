#pragma once
#include <xc/cdefs.h>

#define __STDC_VERSION_SETJMP_H__ 202311L

// Native x86-64 SysV, six preserved integer registers, caller SP and PC.
typedef unsigned long jmp_buf[8];

__XC_BEGIN_DECLS
__attribute__((returns_twice)) int setjmp(jmp_buf environment) __XC_NOEXCEPT;
__XC_NORETURN void longjmp(jmp_buf environment, int value) __XC_NOEXCEPT;
__XC_END_DECLS

#define setjmp(environment) (setjmp)(environment)
