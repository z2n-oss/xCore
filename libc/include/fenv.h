#pragma once
#include <xc/cdefs.h>

#ifdef __XC_LLVM_RUNTIMES
// x86-64 maintains both the x87 environment and the SSE control register.
typedef struct {
    unsigned __x87[7], __mxcsr;
} fenv_t;

typedef unsigned short fexcept_t;

#define FE_DFL_ENV ((const fenv_t *)-1)
#define FE_INVALID 1
#define FE_DIVBYZERO 4
#define FE_OVERFLOW 8
#define FE_UNDERFLOW 16
#define FE_INEXACT 32
#define FE_ALL_EXCEPT (FE_INVALID | FE_DIVBYZERO | FE_OVERFLOW | FE_UNDERFLOW | FE_INEXACT)

#define FE_TONEAREST 0
#define FE_DOWNWARD 0x400
#define FE_UPWARD 0x800
#define FE_TOWARDZERO 0xc00

__XC_BEGIN_DECLS
int fegetround(void) __XC_NOEXCEPT;
int fesetround(int direction) __XC_NOEXCEPT;
int feclearexcept(int exceptions) __XC_NOEXCEPT;
int fetestexcept(int exceptions) __XC_NOEXCEPT;
int feraiseexcept(int exceptions) __XC_NOEXCEPT;
int fegetexceptflag(fexcept_t *flags, int exceptions) __XC_NOEXCEPT;
int fesetexceptflag(const fexcept_t *flags, int exceptions) __XC_NOEXCEPT;
int fegetenv(fenv_t *env) __XC_NOEXCEPT;
int fesetenv(const fenv_t *env) __XC_NOEXCEPT;
int feholdexcept(fenv_t *env) __XC_NOEXCEPT;
int feupdateenv(const fenv_t *env) __XC_NOEXCEPT;
__XC_END_DECLS
#endif
