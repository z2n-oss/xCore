#pragma once
#include <xc/cdefs.h>

__XC_BEGIN_DECLS
int *__xc_errno(void) __XC_NOEXCEPT;
__XC_END_DECLS
#define errno (*__xc_errno())

#define EDOM 1
#define EILSEQ 2
#define ERANGE 3
#define EINVAL 4
#define ENOMEM 5
#define EACCES 6
#define ENOENT 7
#define EBUSY 8
#define ETIMEDOUT 9
#define EPIPE 10
#define EAGAIN 11
#define EFAULT 12
#define ECANCELED 13
#define EEXIST 14
#define ENOEXEC 15
#define EROFS 16
#define ENOTDIR 17
#define EISDIR 18
#define ENOTEMPTY 19
#define EOVERFLOW 20
#define ENOTSUP 21
#define EINTR 22
#define ENODEV 23
#define EIO 24
#define EBADF 25
#define ENOSYS 26
#define E2BIG 27
#define ENOSPC 28
