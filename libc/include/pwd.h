#pragma once
#include <sys/types.h>
#include <xc/cdefs.h>

// NOLINTNEXTLINE(readability-identifier-naming)
struct passwd {
    char *pw_name;
    char *pw_passwd;
    uid_t pw_uid;
    gid_t pw_gid;
    char *pw_gecos;
    char *pw_dir;
    char *pw_shell;
};

__XC_BEGIN_DECLS
struct passwd *getpwuid(uid_t uid);
struct passwd *getpwnam(const char *name);
int getpwuid_r(uid_t uid, struct passwd *entry, char *buffer, size_t size, struct passwd **result);
int getpwnam_r(const char *name, struct passwd *entry, char *buffer, size_t size,
               struct passwd **result);
void setpwent(void);
struct passwd *getpwent(void);
void endpwent(void);
__XC_END_DECLS
