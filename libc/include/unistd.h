#pragma once
#include <xc/cdefs.h>

__XC_BEGIN_DECLS
extern char **environ;
__XC_NORETURN void _exit(int status) __XC_NOEXCEPT;
__XC_END_DECLS
