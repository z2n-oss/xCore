#pragma once
#include <sys/types.h>
#include <xc/cdefs.h>

#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define _SC_NPROCESSORS_ONLN 1
#define _SC_PAGESIZE 2
#define _SC_PAGE_SIZE _SC_PAGESIZE
#define _SC_GETPW_R_SIZE_MAX 3
#define _SC_GETGR_R_SIZE_MAX 4

__XC_BEGIN_DECLS
extern char **environ;
__XC_NORETURN void _exit(int status) __XC_NOEXCEPT;
ssize_t read(int fd, void *buffer, size_t size);
ssize_t write(int fd, const void *buffer, size_t size);
ssize_t pread(int fd, void *buffer, size_t size, off_t offset);
ssize_t pwrite(int fd, const void *buffer, size_t size, off_t offset);
int close(int fd);
int fsync(int fd);
off_t lseek(int fd, off_t offset, int whence);
int link(const char *from, const char *to);
int symlink(const char *target, const char *linkpath);
ssize_t readlink(const char *path, char *buffer, size_t size);
int unlink(const char *path);
int rmdir(const char *path);
int dup(int fd);
int dup2(int source, int target);
int isatty(int fd);
uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
int getgroups(int size, gid_t groups[]);
long sysconf(int name);
__XC_END_DECLS
