#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
constexpr char name[] = "/tmp/open";
constexpr char replacement[] = "/tmp/victim";

bool aliases() {
    if (!isatty(1) || fsync(1) != -1 || errno != EINVAL || lseek(0, 0, SEEK_SET) != -1 ||
        errno != ESPIPE || close(-1) != -1 || errno != EBADF || open(name, O_RDONLY) != -1 ||
        errno != ENOENT)
        return false;
    const int fd = open(name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    const int alias = dup(fd);
    if (fd != 3 || alias != 4 || dup2(fd, fd) != fd || fcntl(fd, F_GETFD) != FD_CLOEXEC ||
        fcntl(alias, F_GETFD) || fcntl(alias, F_SETFD, FD_CLOEXEC) ||
        dup2(alias, INT32_MAX) != INT32_MAX || fcntl(INT32_MAX, F_GETFD) || close(INT32_MAX) ||
        isatty(fd) || errno != ENOTTY || open(name, O_RDWR | O_CREAT | O_EXCL, 0600) != -1 ||
        errno != EEXIST)
        return false;

    unsigned char data[513], out[sizeof(data)]{};
    for (unsigned i = 0; i < sizeof(data); ++i)
        data[i] = static_cast<unsigned char>(i);
    if (write(fd, data, sizeof(data)) != sizeof(data) ||
        lseek(alias, 0, SEEK_CUR) != sizeof(data) || lseek(fd, -1, SEEK_SET) != -1 ||
        errno != EINVAL || pread(alias, out, sizeof(out), 0) != sizeof(out) ||
        memcmp(out, data, sizeof(data)) || fcntl(alias, F_SETFL, O_APPEND) ||
        fcntl(fd, F_GETFL) != (O_RDWR | O_APPEND) || lseek(fd, 0, SEEK_SET) ||
        write(alias, "X", 1) != 1 || lseek(fd, 0, SEEK_CUR) != 514 || pwrite(fd, "Z", 1, 2) != 1 ||
        lseek(alias, 0, SEEK_CUR) != 514 || lseek(fd, 2, SEEK_SET) != 2 ||
        read(alias, out, 1) != 1 || out[0] != 'Z')
        return false;

    const int other = open(replacement, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (other < 0 || write(other, "old", 3) != 3 || rename(name, replacement) ||
        pread(other, out, 3, 0) != 3 || memcmp(out, "old", 3) || remove(replacement) ||
        open(replacement, O_RDONLY) != -1 || errno != ENOENT)
        return false;
    const int fresh = open(replacement, O_CREAT | O_RDONLY, 0600);
    if (fresh < 0 || read(fresh, out, 1) != 0 || write(fresh, "z", 1) != -1 || errno != EBADF ||
        lseek(alias, -1, SEEK_END) != 513 || read(alias, out, 1) != 1 || out[0] != 'X' ||
        pwrite(alias, "xy", 2, 4095) != 2 || write(fd, "x", 1) != 1 || fsync(fd) ||
        dup2(alias, other) != other || close(alias) || close(fd) ||
        lseek(other, 0, SEEK_END) != 4098)
        return false;
    constexpr off_t distant = (off_t{1} << 40) + 9;
    if (pwrite(other, "end", 3, distant) != 3 || lseek(other, 0, SEEK_CUR) != 4098 ||
        pread(other, out, 5, distant - 2) != 5 || memcmp(out, "\0\0end", 5))
        return false;
    return !close(other) && !close(fresh) && !unlink(replacement) && unlink("/tmp") == -1 &&
           errno == EISDIR;
}

bool archive() {
    const int fd = open("/boot/LICENSE", O_RDONLY);
    unsigned char all[5000], part[32];
    return fd >= 0 && read(fd, all, sizeof(all)) == sizeof(all) &&
           pread(fd, part, sizeof(part), 4090) == sizeof(part) &&
           !memcmp(part, all + 4090, sizeof(part)) && lseek(fd, 0, SEEK_CUR) == sizeof(all) &&
           !close(fd) && open("/boot/LICENSE", O_WRONLY) == -1 && errno == EROFS &&
           rename("/boot/LICENSE", name) == -1 && errno == EROFS;
}

struct Writer {
    int fd;
    unsigned id;
};

struct Row {
    unsigned id, sequence, check;
};

int append(void *argument) {
    const auto &writer = *static_cast<Writer *>(argument);
    for (unsigned sequence = 0; sequence < 64; ++sequence) {
        const Row row{writer.id, sequence, ~sequence};
        if (write(writer.fd, &row, sizeof(row)) != sizeof(row))
            return 1;
    }
    return 0;
}

bool verify(int fd) {
    Row rows[128];
    if (pread(fd, rows, sizeof(rows), 0) != sizeof(rows))
        return false;
    unsigned seen[2]{};
    for (const auto &row : rows)
        if (row.id >= 2 || row.sequence != seen[row.id]++ || row.check != ~row.sequence)
            return false;
    return seen[0] == 64 && seen[1] == 64;
}

bool parallel() {
    Writer first{open(name, O_CREAT | O_RDWR | O_APPEND, 0600), 0};
    Writer second{open(name, O_WRONLY | O_APPEND), 1};
    xc::Thread peer;
    if (first.fd < 0 || second.fd < 0 || unlink(name) ||
        peer.start(append, &second) != xc::Status::ok || append(&first))
        return false;
    const auto rc = peer.join();
    return rc && !*rc && verify(first.fd) && !close(first.fd) && !close(second.fd);
}

bool fork_offsets() {
    const auto fd = open(name, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    const auto alias = dup(fd);
    if (fd < 0 || alias < 0 || unlink(name))
        return false;
    auto pid = xc::fork_process();
    if (!pid)
        return false;
    const bool child = !*pid;
    Writer writer{child ? alias : fd, unsigned(child)};
    if (append(&writer)) {
        if (child)
            _exit(1);
        return false;
    }
    if (child)
        _exit(fcntl(fd, F_SETFD, 0) || close(fd) || fcntl(alias, F_SETFL, O_APPEND) ? 2 : 0);
    const auto exit = xc::wait_process(*pid);
    return exit && exit->vector < 0 && !exit->code && lseek(fd, 0, SEEK_CUR) == 128 * sizeof(Row) &&
           fcntl(fd, F_GETFD) == FD_CLOEXEC && fcntl(fd, F_GETFL) == (O_RDWR | O_APPEND) &&
           verify(alias) && !close(alias) && !close(fd);
}

bool seeks() {
    const auto fd = open("/boot/LICENSE", O_RDONLY);
    if (fd < 0)
        return false;
    const auto pid = xc::fork_process();
    if (!pid)
        return false;
    for (int i = 0; i < 127; ++i)
        if (lseek(fd, 1, SEEK_CUR) < 0)
            _exit(1);
    if (!*pid)
        _exit(0);
    const auto child = xc::wait_process(*pid);
    return child && child->vector < 0 && !child->code && lseek(fd, 0, SEEK_CUR) == 254 &&
           !close(fd);
}

bool inherited() {
    auto memory = xc::create_memory(1);
    if (!memory)
        return false;
    auto shared = xc::Mapping::map(memory->get(), true);
    const int fd = open(name, O_CREAT | O_RDWR, 0600);
    if (!shared || fd < 0 || write(fd, "live", 4) != 4 || unlink(name))
        return false;
    auto &ready = *shared->data<unsigned>();
    auto pid = xc::fork_process();
    if (!pid)
        return false;
    const bool child = !*pid;
    // Both processes allocate the same ordinal after fork. Reusing the
    // partially filled inherited page would silently couple these opens.
    const auto own = open("/boot/LICENSE", O_RDONLY);
    const int offset = child ? 10 : 20;
    if (own < 0 || lseek(own, offset, SEEK_SET) != offset) {
        if (child)
            _exit(1);
        return false;
    }
    if (!child && close(fd))
        return false;
    __atomic_fetch_add(&ready, 1, __ATOMIC_ACQ_REL);
    xc::wake_word(ready);
    while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) != 2)
        if (xc::wait_word(ready, 1, 5000) == xc::Status::timeout)
            _exit(2);
    const bool isolated = lseek(own, 0, SEEK_CUR) == offset && !close(own);
    if (child) {
        char value[4];
        _exit(isolated && pread(fd, value, sizeof(value), 0) == 4 && !memcmp(value, "live", 4) ? 0
                                                                                               : 3);
    }
    const auto result = xc::wait_process(*pid);
    return isolated && result && result->vector < 0 && !result->code;
}

bool race() {
    const int fd = open(name, O_CREAT | O_RDWR, 0600);
    if (fd < 0 || write(fd, "A", 1) != 1)
        return false;
    xc::Thread peer;
    const auto reader = [](void *arg) {
        const auto fd = *static_cast<int *>(arg);
        for (unsigned i = 0; i < 128; ++i) {
            char c = 0;
            if (pread(fd, &c, 1, 0) != 1 || c != 'A')
                return 1;
        }
        return 0;
    };
    auto slot = fd;
    if (peer.start(reader, &slot) != xc::Status::ok)
        return false;
    for (unsigned i = 0; i < 64; ++i) {
        const int replacement = open(name, O_RDONLY);
        if (replacement < 0 || dup2(replacement, fd) != fd || close(replacement))
            return false;
    }
    auto done = peer.join();
    return done && !*done && !close(fd) && !remove(name);
}

bool pages() {
    constexpr unsigned count = 289;
    int slots[count];
    for (unsigned i = 0; i < count; ++i) {
        const int fd = open("/boot/LICENSE", O_RDONLY);
        if (fd < 0 || lseek(fd, i, SEEK_SET) != i)
            return false;
        slots[i] = fd;
    }
    for (unsigned i = 0; i < count; ++i)
        if (lseek(slots[i], 0, SEEK_CUR) != i || close(slots[i]))
            return false;
    return true;
}

int metadata() {
    struct stat entry{}, other{};
    if (fstat(-1, &entry) != -1 || errno != EBADF || fstat(1, &entry) || !S_ISCHR(entry.st_mode) ||
        !entry.st_rdev || entry.st_uid != UINT32_MAX || stat("", &entry) != -1 || errno != ENOENT ||
        stat("/tmp", nullptr) != -1 || errno != EFAULT)
        return 20;

    // Threads share the entire process mask. Fork gives each side its own copy.
    xc::Thread peer;
    auto change = [](void *) { return umask(0027) == 0777 ? 0 : 1; };
    if (umask(0777) != 0022 || peer.start(change, nullptr) != xc::Status::ok)
        return 21;
    const auto joined = peer.join();
    if (!joined || *joined)
        return 22;
    const auto pid = xc::fork_process();
    if (!pid)
        return 23;
    if (!*pid)
        _exit(umask(0077) == 0027 && !stat(".", &entry) && !stat("/tmp", &other) &&
                      entry.st_dev == other.st_dev && entry.st_ino == other.st_ino
                  ? 0
                  : 1);
    const auto child = xc::wait_process(*pid);
    if (!child || child->vector >= 0 || child->code)
        return 24;

    constexpr auto dir = "/tmp/modes";
    constexpr auto path = "modes/live";
    if (mkdir(dir, 0777) || stat(dir, &entry) || !S_ISDIR(entry.st_mode) ||
        (entry.st_mode & 0777) != 0750 || mkdir(dir, 0777) != -1 || errno != EEXIST)
        return 25;
    const auto fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0666);
    if (fd < 0 || write(fd, "abc", 3) != 3 || lstat(path, &entry) || !S_ISREG(entry.st_mode) ||
        (entry.st_mode & 0777) != 0640 || entry.st_size != 3 || entry.st_nlink != 1 ||
        !entry.st_ino || entry.st_blocks <= 0 || entry.st_blksize <= 0 || entry.st_mtim.tv_nsec)
        return 26;
    if (rmdir(path) != -1 || errno != ENOTDIR || rmdir(dir) != -1 || errno != ENOTEMPTY ||
        link(path, "/tmp/modes/copy") != -1 || errno != ENOTSUP ||
        chmod(path, S_ISUID | 0600) != -1 || errno != ENOTSUP || chmod(path, 0601))
        return 27;
    const int alias = dup(fd);
    if (alias < 0 || close(fd) || fstat(alias, &other) || entry.st_dev != other.st_dev ||
        entry.st_ino != other.st_ino || entry.st_uid != other.st_uid ||
        entry.st_gid != other.st_gid || (other.st_mode & 0777) != 0601 ||
        lseek(alias, 0, SEEK_CUR) != 3)
        return 28;

    // Reusing a name must not redirect the open description's attributes.
    if (unlink(path) || stat(path, &other) != -1 || errno != ENOENT || fstat(alias, &other) ||
        other.st_ino != entry.st_ino || other.st_nlink || other.st_size != 3)
        return 29;
    const int fresh = creat(path, 0);
    if (fresh < 0 || fstat(fresh, &other) || other.st_ino == entry.st_ino ||
        (other.st_mode & 0777) || close(fresh) || close(alias) || unlink(path) || rmdir(dir))
        return 30;
    return 48;
}

// Only a test image with a disposable data volume runs this mode.
bool disk() {
    constexpr auto source =
        "/xcore-open-description-with-a-component-longer-than-the-inline-path-field.bin";
    constexpr auto target = "/xcore-replaced.bin";
    const int file = open(source, O_RDWR | O_CREAT | O_EXCL, 0600);
    const int victim = open(target, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (file < 0 || victim < 0 || rename(source, name) != -1 || errno != EXDEV)
        return false;
    unsigned char data[4113], copy[sizeof(data)];
    for (unsigned i = 0; i < sizeof(data); ++i)
        data[i] = static_cast<unsigned char>(i);
    return write(file, data, sizeof(data)) == sizeof(data) && !fsync(file) &&
           write(victim, "old", 3) == 3 && !rename(source, target) && !unlink(target) &&
           pread(victim, copy, 3, 0) == 3 && !memcmp(copy, "old", 3) &&
           pread(file, copy, sizeof(copy), 0) == sizeof(copy) &&
           !memcmp(copy, data, sizeof(copy)) && !close(victim) && !fsync(file) && !close(file);
}

int survive(const char *path) {
    const int gate = open("/tmp/phase", O_RDONLY);
    const int report = open("/tmp/progress", O_WRONLY);
    const int fd = open(path, O_CREAT | O_RDWR, 0600);
    if (gate < 0 || report < 0 || fd < 0 || write(fd, "saved", 5) != 5 || unlink(path) ||
        write(report, "ready", 5) != 5)
        return 5;

    const auto limit = xc::Deadline::after(10000);
    while (limit.remaining_ns()) {
        char value[5];
        if (pread(gate, value, 1, 0) == 1 && value[0] == 'B') {
            if (pread(fd, value, 5, 0) != 5 || memcmp(value, "saved", 5) ||
                write(fd, "!", 1) != 1 || lseek(fd, 0, SEEK_END) != 6 ||
                pwrite(report, "passed", 6, 0) != 6)
                return 6;
            return 0;
        }
        xc::sleep_ms(1);
    }
    return 7;
}
} // namespace

int main(int argc, char **argv) {
    if (argc > 1) {
        if (!strcmp(argv[1], "mask"))
            return umask(0) == 0077 ? 49 : 14;
        if (!strcmp(argv[1], "metadata"))
            return argc == 3 && strlen(argv[2]) == 4000 && argv[2][3999] == 'y' ? metadata() : 15;
        if (*argv[1] == 'd')
            return disk() ? 47 : 13;
        if (*argv[1] == 'r')
            return survive(name);
        if (!strcmp(argv[1], "ext2"))
            return survive("/home/alice/open");
        if (*argv[1] == 'o')
            return isatty(1) && open(name, O_RDONLY) == -1 && (errno == EPIPE || errno == ENODEV)
                       ? 45
                       : 8;
        // Leave both metadata and a distant populated block on each
        // detached file. The host compares resources after fault recovery.
        const auto *path = !strcmp(argv[1], "lost") ? "/home/alice/open" : name;
        for (int i = 0; i < 73; ++i) {
            const auto fd = open(path, O_CREAT | O_RDWR | O_EXCL, 0600);
            if (fd < 0 || pwrite(fd, "x", 1, 8192) != 1 || unlink(path))
                return 9;
        }
        __builtin_trap();
    }
    if (!aliases())
        return 1;
    if (!archive())
        return 2;
    if (!parallel())
        return 3;
    if (!inherited())
        return 4;
    if (!fork_offsets() || !seeks())
        return 10;
    if (!race())
        return 11;
    return pages() ? 44 : 12;
}
