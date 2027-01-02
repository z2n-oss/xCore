#include "descriptor.hpp"
#include "../error.hpp"
#include "client/file_io.hpp"
#include "client/files.hpp"
#include "protocol/terminal.hpp"
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

namespace xc::libc::io {
namespace {
using namespace services;

int file_error(Status status) {
    if (status == Status::missing)
        return fail(ESTALE);
    if (status == Status::limit)
        return fail(ENOSPC);
    return fail(status);
}

int path_error(Status status) {
    if (status == Status::too_large)
        return fail(ENAMETOOLONG);
    if (status == Status::limit)
        return fail(ENOSPC);
    return fail(status);
}

u16 permissions(mode_t mode) {
    return u16(mode & ~file_creation_mask());
}

int erase(const char *name, FileOp op) {
    auto target = fs::resolve(name);
    if (!target)
        return path_error(target.error());
    NameOperation active;
    const auto result = fs::query(op, *target, 0);
    return result ? 0 : path_error(result.error());
}

int change_mode(const char *name, mode_t mode, FileOp op) {
    const bool create = op == FileOp::mkdir;
    if (mode & ~(create ? 0777u : 03777u))
        return fail(ENOTSUP);
    auto target = fs::resolve(name);
    if (!target)
        return path_error(target.error());
    NameOperation active;
    const auto status =
        create ? fs::mkdir(*target, permissions(mode)) : fs::chmod(*target, u16(mode));
    return status == Status::ok ? 0 : path_error(status);
}

int pair_paths(const char *from, const char *to, FileOp op) {
    auto source = fs::resolve(from);
    if (!source)
        return path_error(source.error());
    auto target = fs::resolve(to);
    if (!target)
        return path_error(target.error());
    if (source->port != target->port)
        return fail(EXDEV);
    NameOperation active;
    const auto status = fs::pair(op, *source, *target);
    return status == Status::ok ? 0 : path_error(status);
}

int describe(struct stat *out, dev_t device, const fs::Metadata &info) {
    if (info.size > INT64_MAX || info.blocks > INT64_MAX)
        return fail(EOVERFLOW);
    *out = {.st_dev = device,
            .st_ino = info.inode,
            .st_mode = info.mode,
            .st_nlink = info.links,
            .st_uid = info.uid,
            .st_gid = info.gid,
            .st_rdev = 0,
            .st_size = off_t(info.size),
            .st_atim = {info.atime, 0},
            .st_mtim = {info.mtime, 0},
            .st_ctim = {info.ctime, 0},
            .st_blksize = info.block_size,
            .st_blocks = blkcnt_t(info.blocks)};
    return 0;
}

int attributes(const char *name, struct stat *out, bool follow) {
    if (!out)
        return fail(EFAULT);
    const auto target = fs::resolve(name);
    if (!target)
        return path_error(target.error());
    NameOperation active;
    auto info = fs::attributes(*target, follow);
    return info ? describe(out, index(target->mount), *info) : path_error(info.error());
}

// Right-align an input event. Updating the remaining byte count publishes
// the complete suffix to the next reader, even after an interrupted call.
ssize_t terminal(bool writing, void *buffer, usize size) {
    const auto port = service(Slot::terminal);
    if (!port)
        return fail(ENODEV);
    if (!writing) {
        auto &input = terminal_input();
        auto left = __atomic_load_n(&input.remaining, __ATOMIC_ACQUIRE);
        if (!left) {
            const auto rc = request(port, message(TerminalOp::input));
            if (rc.status != Status::ok)
                return fail(rc.status);
            left = rc.message.length;
            if (left > sizeof(input.data))
                return fail(EIO);
            memcpy(input.data + sizeof(input.data) - left, rc.message.text, left);
        }
        if (left > sizeof(input.data))
            return fail(EIO);
        const auto count = min(size, left);
        memcpy(buffer, input.data + sizeof(input.data) - left, count);
        __atomic_store_n(&input.remaining, left - count, __ATOMIC_RELEASE);
        return ssize_t(count);
    }
    usize sent = 0;
    while (sent < size) {
        auto m = message(TerminalOp::print);
        m.length = min(size - sent, sizeof(m.text));
        memcpy(m.text, static_cast<const u8 *>(buffer) + sent, m.length);
        const auto status = request(port, m).status;
        if (status != Status::ok)
            return sent ? ssize_t(sent) : fail(status);
        sent += m.length;
    }
    return ssize_t(sent);
}

ssize_t io(int fd, void *buffer, usize size, bool writing, const off_t *position = nullptr) {
    auto file = acquire(fd);
    if (!file || file->access == (writing ? O_RDONLY : O_WRONLY))
        return fail(EBADF);
    if (size > INT64_MAX || (position && *position < 0))
        return fail(EINVAL);
    if (position && file->terminal())
        return fail(ESPIPE);
    if (!size)
        return 0;
    if (!buffer)
        return fail(EFAULT);

    auto &cursor = *file->cursor;
    SharedMutex::Guard serial;
    if (!position) {
        auto guard = cursor.mutex.lock();
        if (!guard)
            return fail(guard.error());
        serial = std::move(*guard);
        if (file->terminal())
            return terminal(writing, buffer, size);
    }
    const auto offset = position ? *position : cursor.position();
    const auto append = !position && cursor.append();
    const auto op = !writing ? FileOp::read_at : append ? FileOp::append_at : FileOp::write_at;
    auto result = fs::transfer(file->port, file->lease.get(), op, buffer, size, offset);
    if (!result)
        return file_error(result.error());
    if (!position)
        cursor.set(off_t(result->offset + result->count), append);
    return ssize_t(result->count);
}
} // namespace

extern "C" {
int open(const char *name, int flags, ...) {
    constexpr auto supported = O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_APPEND | O_CLOEXEC;
    const auto access = flags & O_ACCMODE;
    if ((flags & ~supported) || access == O_ACCMODE)
        return fail(EINVAL);
    u64 options = (access != O_WRONLY ? fs::readable : 0) |
                  (access != O_RDONLY ? fs::writable : 0) | (flags & O_CREAT ? fs::create : 0) |
                  (flags & O_EXCL ? fs::exclusive : 0) | (flags & O_TRUNC ? fs::truncate : 0);
    if (!fs::valid_open(options))
        return fail(EINVAL);
    if (flags & O_CREAT) {
        va_list arguments;
        va_start(arguments, flags);
        const auto mode = va_arg(arguments, mode_t);
        va_end(arguments);
        if (mode & ~0777u)
            return fail(ENOTSUP);
        options = fs::with_mode(options, permissions(mode));
    }
    auto target = fs::resolve(name);
    if (!target)
        return path_error(target.error());
    auto slot = reserve(flags, target->port, index(target->mount));
    if (!slot)
        return fail(slot.error() == Status::limit ? EMFILE : error(slot.error()));
    auto lease = create_lease(target->port);
    if (!lease)
        return fail(lease.error() == Status::limit ? EMFILE : error(lease.error()));
    if (const auto opened = fs::open(*target, lease->get(), options); !opened)
        return path_error(opened.error());
    slot->get().file->lease = std::move(*lease);
    return publish(std::move(*slot));
}

int creat(const char *name, mode_t mode) {
    return open(name, O_CREAT | O_WRONLY | O_TRUNC, mode);
}

mode_t umask(mode_t mask) {
    return xc::set_file_creation_mask(mask);
}

int stat(const char *name, struct stat *out) {
    return attributes(name, out, true);
}

int lstat(const char *name, struct stat *out) {
    return attributes(name, out, false);
}

int fstat(int fd, struct stat *out) {
    auto file = acquire(fd);
    if (!file)
        return fail(EBADF);
    if (!out)
        return fail(EFAULT);
    if (file->terminal()) {
        if (!service(Slot::terminal))
            return fail(ENODEV);
        // The single console has no directory entry or Unix owner.
        constexpr dev_t console = index(Slot::terminal);
        *out = {};
        out->st_dev = out->st_rdev = console;
        out->st_ino = 1;
        out->st_mode = S_IFCHR;
        out->st_uid = out->st_gid = UINT32_MAX;
        return 0;
    }
    const auto info = fs::attributes(file->port, file->lease.get());
    return info ? describe(out, file->device, *info) : file_error(info.error());
}

int mkdir(const char *name, mode_t mode) {
    return change_mode(name, mode, FileOp::mkdir);
}

int chmod(const char *name, mode_t mode) {
    return change_mode(name, mode, FileOp::chmod);
}

int unlink(const char *name) {
    return erase(name, FileOp::remove);
}

int rmdir(const char *name) {
    return erase(name, FileOp::rmdir);
}

int remove(const char *name) {
    return erase(name, FileOp::remove_any);
}

int rename(const char *from, const char *to) {
    return pair_paths(from, to, FileOp::rename);
}

int link(const char *from, const char *to) {
    return pair_paths(from, to, FileOp::link);
}

int symlink(const char *raw_target, const char *linkpath) {
    const auto link = fs::resolve(linkpath);
    if (!link)
        return path_error(link.error());
    NameOperation active;
    const auto rc = fs::symlink(raw_target, *link);
    return rc == Status::ok ? 0 : path_error(rc);
}

ssize_t readlink(const char *name, char *buffer, size_t size) {
    if (size > INT64_MAX)
        return fail(EINVAL);
    const auto link = fs::resolve(name);
    if (!link)
        return path_error(link.error());
    NameOperation active;
    const auto count = fs::readlink(*link, buffer, size);
    return count ? ssize_t(*count) : path_error(count.error());
}

int fsync(int fd) {
    auto file = acquire(fd);
    if (!file)
        return fail(EBADF);
    if (file->terminal())
        return fail(EINVAL);
    const auto rc = fs::sync(file->port);
    return rc == Status::ok ? 0 : file_error(rc);
}

off_t lseek(int fd, off_t offset, int whence) {
    auto file = acquire(fd);
    if (!file)
        return fail(EBADF);
    if (file->terminal())
        return fail(ESPIPE);
    auto &cursor = *file->cursor;
    auto guard = cursor.mutex.lock();
    if (!guard)
        return fail(guard.error());
    off_t base = 0;
    if (whence == SEEK_CUR)
        base = cursor.position();
    else if (whence == SEEK_END) {
        auto size = fs::extent(file->port, file->lease.get());
        if (!size)
            return file_error(size.error());
        base = off_t(*size);
    } else if (whence != SEEK_SET)
        return fail(EINVAL);
    off_t next;
    if (__builtin_add_overflow(base, offset, &next))
        return fail(EOVERFLOW);
    if (next < 0)
        return fail(EINVAL);
    cursor.set(next, cursor.append());
    return next;
}

ssize_t read(int fd, void *buffer, size_t size) {
    return io(fd, buffer, size, false);
}

ssize_t write(int fd, const void *buffer, size_t size) {
    return io(fd, const_cast<void *>(buffer), size, true);
}

ssize_t pread(int fd, void *buffer, size_t size, off_t offset) {
    return io(fd, buffer, size, false, &offset);
}

ssize_t pwrite(int fd, const void *buffer, size_t size, off_t offset) {
    return io(fd, const_cast<void *>(buffer), size, true, &offset);
}
}
} // namespace xc::libc::io
