#include <errno.h>
#include <grp.h>
#include <fcntl.h>
#include <pthread.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr))                                                                               \
            return 1000 + __LINE__;                                                                \
    } while (0)

struct Results {
    struct passwd *user;
    struct group *group;
};

static void *lookup(void *argument) {
    const struct Results *parent = argument;
    const struct passwd *user = getpwuid(getuid());
    const struct group *group = getgrgid(getgid());
    if (!user || !group || user == parent->user || group == parent->group ||
        user->pw_uid != parent->user->pw_uid || group->gr_gid != parent->group->gr_gid)
        return nullptr;
    return getpwent() && getgrent() ? argument : nullptr;
}

static bool memberships(const char *name) {
    const int count = getgroups(0, nullptr);
    if (count <= 0)
        return count == 0;
    gid_t *ids = malloc((size_t)count * sizeof(*ids));
    if (!ids)
        return false;
    bool good = (count == 1 || (getgroups(count - 1, ids) == -1 && errno == EINVAL)) &&
                getgroups(count, ids) == count;
    for (int i = 0; good && i < count; ++i) {
        const struct group *group = getgrgid(ids[i]);
        if (!group || group->gr_gid != ids[i] || (i && ids[i] <= ids[i - 1])) {
            good = false;
            break;
        }
        char **member = group->gr_mem;
        while (*member && strcmp(*member, name))
            ++member;
        good = *member != nullptr;
    }
    free(ids);
    return good;
}

static int session(uid_t uid, gid_t gid) {
    CHECK(uid && gid && uid != UINT32_MAX && gid != UINT32_MAX && geteuid() == uid &&
          getegid() == gid);
    const long bytes = sysconf(_SC_GETPW_R_SIZE_MAX);
    CHECK(bytes > 0);
    char *text = malloc((size_t)bytes);
    struct passwd entry, *user;
    CHECK(text && getpwuid_r(uid, &entry, text, 1, &user) == ERANGE && !user);
    CHECK(!getpwuid_r(uid, &entry, text, (size_t)bytes, &user) && user == &entry &&
          user->pw_uid == uid && user->pw_gid == gid && !strcmp(user->pw_passwd, "*") &&
          !strncmp(user->pw_dir, "/home/", 6) && !strcmp(user->pw_dir + 6, user->pw_name) &&
          !strcmp(user->pw_shell, "/boot/shell"));
    CHECK(memberships(user->pw_name));

    errno = EDOM;
    CHECK(sysconf(_SC_GETGR_R_SIZE_MAX) == -1 && errno == EDOM);
    struct Results results = {getpwnam(user->pw_name), getgrgid(gid)};
    CHECK(results.user && results.user->pw_uid == uid && results.group &&
          results.group->gr_gid == gid && !strcmp(results.group->gr_passwd, "*"));
    char **names = results.group->gr_mem;
    size_t room = strlen(results.group->gr_name) + 3 + 2 * sizeof(char *);
    for (size_t i = 0; names[i]; ++i)
        room += strlen(names[i]) + 1 + sizeof(char *);
    char *space = malloc(room + 1);
    struct group row, *group;
    CHECK(space && getgrgid_r(gid, &row, space, 1, &group) == ERANGE && !group);
    CHECK(!getgrnam_r(results.group->gr_name, &row, space + 1, room, &group) && group == &row &&
          group->gr_gid == gid && (uintptr_t)group->gr_mem % _Alignof(char *) == 0);

    pthread_t thread;
    void *result = nullptr;
    CHECK(!pthread_create(&thread, nullptr, lookup, &results) && !pthread_join(thread, &result) &&
          result == &results);
    setpwent();
    bool found = false;
    while ((user = getpwent()))
        found |= user->pw_uid == uid;
    endpwent();
    CHECK(found);
    setgrent();
    found = false;
    while ((group = getgrent()))
        found |= group->gr_gid == gid;
    endgrent();
    CHECK(found);
    free(space);
    free(text);
    return 62;
}

static int revoked(uid_t uid) {
    struct timespec start, now;
    CHECK(uid != UINT32_MAX && getpwuid(uid) && !clock_gettime(CLOCK_MONOTONIC, &start));
    const int progress = open("/tmp/progress", O_WRONLY);
    const int lease = open("/home/alice/test", O_RDONLY);
    CHECK(progress >= 0 && lease >= 0 && write(progress, "ready", 5) == 5);
    const struct timespec delay = {.tv_nsec = 10000000};
    do {
        CHECK(!nanosleep(&delay, nullptr));
        if (getuid() == UINT32_MAX) {
            CHECK(errno == EACCES && getgroups(0, nullptr) == -1 && errno == EACCES &&
                  !getpwuid(uid) && errno == EACCES);
            char data[7];
            CHECK(open("/home/alice/test", O_RDONLY) == -1 && errno == EACCES &&
                  open("/tmp/progress", O_WRONLY) == -1 && errno == EACCES);
            CHECK(read(lease, data, sizeof(data)) == 7 && !memcmp(data, "durable", 7) &&
                  !close(lease) && pwrite(progress, "revoked", 7, 0) == 7 && !close(progress));
            return 63;
        }
        CHECK(!clock_gettime(CLOCK_MONOTONIC, &now));
    } while (now.tv_sec - start.tv_sec < 10);
    return 64;
}

int main(int argc, char **argv) {
    const uid_t uid = getuid();
    const gid_t gid = getgid();
    CHECK(getgroups(-1, nullptr) == -1 && errno == EINVAL);
    if (argc > 1) {
        if (!strcmp(argv[1], "session"))
            return session(uid, gid);
        if (!strcmp(argv[1], "revoked"))
            return revoked(uid);
        return 65;
    }
    CHECK(uid == UINT32_MAX && gid == UINT32_MAX && geteuid() == uid && getegid() == gid &&
          getgroups(0, nullptr) == 0);
    CHECK(!getpwuid(uid) && errno == EACCES && !getgrgid(gid) && errno == EACCES);
    return 61;
}
