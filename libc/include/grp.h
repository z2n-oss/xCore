#pragma once
#include <sys/types.h>
#include <xc/cdefs.h>

// NOLINTNEXTLINE(readability-identifier-naming)
struct group {
    char *gr_name;
    char *gr_passwd;
    gid_t gr_gid;
    char **gr_mem;
};

__XC_BEGIN_DECLS
struct group *getgrgid(gid_t gid);
struct group *getgrnam(const char *name);
int getgrgid_r(gid_t gid, struct group *entry, char *buffer, size_t size, struct group **result);
int getgrnam_r(const char *name, struct group *entry, char *buffer, size_t size,
               struct group **result);
void setgrent(void);
struct group *getgrent(void);
void endgrent(void);
__XC_END_DECLS
