#pragma once
#include <xc/abi.hpp>
#include <errno.h>

namespace xc::libc {
// Callers with a more specific contract (e.g. EMFILE) translate locally.
constexpr int error(Status status) {
    switch (status) {
    case Status::ok:
        return 0;
    case Status::invalid:
        return EINVAL;
    case Status::denied:
        return EACCES;
    case Status::missing:
        return ENOENT;
    case Status::busy:
        return EBUSY;
    case Status::timeout:
        return ETIMEDOUT;
    case Status::peer_closed:
        return EPIPE;
    case Status::no_memory:
        return ENOMEM;
    case Status::limit:
        return EAGAIN;
    case Status::fault:
        return EFAULT;
    case Status::cancelled:
        return ECANCELED;
    case Status::conflict:
        return EEXIST;
    case Status::bad_image:
        return ENOEXEC;
    case Status::read_only:
        return EROFS;
    case Status::not_directory:
        return ENOTDIR;
    case Status::is_directory:
        return EISDIR;
    case Status::not_empty:
        return ENOTEMPTY;
    case Status::too_large:
        return EOVERFLOW;
    case Status::unsupported:
        return ENOTSUP;
    case Status::interrupted:
        return EINTR;
    case Status::unavailable:
        return ENODEV;
    case Status::loop:
        return ELOOP;
    }
    return EIO;
}

inline int fail(int code) {
    errno = code;
    return -1;
}

inline int fail(Status status) {
    return fail(error(status));
}
} // namespace xc::libc
