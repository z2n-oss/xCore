// Run only after the private root test has logged in as alice.
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define DIR "/home/alice/links-xcore"
#define SUB DIR "/child"
#define FILE_PATH DIR "/value"
#define LINK_PATH SUB "/relative"

static int exact(const char *name, const char *text) {
    char buffer[512];
    const size_t length = strlen(text);
    memset(buffer, '?', sizeof(buffer));
    return length < sizeof(buffer) && readlink(name, buffer, sizeof(buffer)) == (ssize_t)length &&
           !memcmp(buffer, text, length) && buffer[length] == '?';
}

int main(void) {
    if (mkdir(DIR, 0700) || mkdir(SUB, 0700))
        return 1;
    const int fd = open(FILE_PATH, O_CREAT | O_WRONLY | O_EXCL, 0600);
    if (fd < 0 || write(fd, "bytes", 5) != 5 || close(fd))
        return 2;

    struct stat node, link_info;
    if (symlink("../value", LINK_PATH) || !exact(LINK_PATH, "../value") ||
        lstat(LINK_PATH, &link_info) || !S_ISLNK(link_info.st_mode) || link_info.st_size != 8 ||
        stat(LINK_PATH, &node) || !S_ISREG(node.st_mode) || node.st_size != 5)
        return 3;
    char short_read[] = "????";
    if (readlink(LINK_PATH, short_read, 3) != 3 || memcmp(short_read, "../?", 4) ||
        readlink(LINK_PATH, short_read, 0) != -1 || errno != EINVAL ||
        readlink(FILE_PATH, short_read, 1) != -1 || errno != EINVAL)
        return 4;

    if (node.st_uid != getuid() || node.st_gid != getgid() || node.st_nlink != 1 ||
        link(FILE_PATH, DIR "/alias") || stat(DIR "/alias", &link_info) ||
        link_info.st_ino != node.st_ino || link_info.st_nlink != 2 || unlink(DIR "/alias"))
        return 9;
    if (symlink("/etc/accounts", DIR "/private") || open(DIR "/private", O_RDONLY) != -1 ||
        errno != EACCES || unlink(DIR "/private") || chmod(SUB, 0600) ||
        stat(SUB "/../value", &node) != -1 || errno != EACCES || chmod(SUB, 0700))
        return 10;

    // The target is text even when its prefix names a different service.
    // A long link name also needs a writable output page on a short read.
    const char *long_path = DIR "/a-link-name-which-does-not-fit-in-the-inline-path-field";
    const char *raw = "/tmp//absent/../target";
    if (symlink(raw, long_path) || !exact(long_path, raw) || unlink(long_path) ||
        symlink("target", "/tmp/unsupported-link") != -1 || errno != ENOTSUP)
        return 5;

    // A short link name and a long target use different request and reply
    // sizes. The target may dangle and is never resolved by readlink.
    char large[377];
    memset(large, 'v', sizeof(large) - 1);
    large[sizeof(large) - 1] = 0;
    if (symlink(large, DIR "/large") || !exact(DIR "/large", large) ||
        readlink(DIR "/large", short_read, 3) != 3 || memcmp(short_read, "vvv?", 4) ||
        unlink(DIR "/large"))
        return 6;
    if (symlink("loop", DIR "/loop") || stat(DIR "/loop", &node) != -1 || errno != ELOOP ||
        !exact(DIR "/loop", "loop") || unlink(DIR "/loop"))
        return 7;
    if (unlink(FILE_PATH) || stat(LINK_PATH, &node) != -1 || errno != ENOENT ||
        !exact(LINK_PATH, "../value") || unlink(LINK_PATH) || rmdir(SUB) || rmdir(DIR))
        return 8;
    return 53;
}
