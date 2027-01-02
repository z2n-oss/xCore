#pragma once
#include <sys/types.h>
#include <xc/cdefs.h>

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_ACCMODE 3
#define O_CREAT 4
#define O_EXCL 8
#define O_TRUNC 16
#define O_APPEND 32
#define O_CLOEXEC 64
#define F_GETFL 1
#define F_SETFL 2
#define F_GETFD 3
#define F_SETFD 4
#define FD_CLOEXEC 1

__XC_BEGIN_DECLS
int open(const char *path, int flags, ...);
int creat(const char *path, mode_t mode);
int fcntl(int fd, int operation, ...);
__XC_END_DECLS
