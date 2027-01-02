#include "error.hpp"
#include "protocol/credentials.hpp"
#include <xc/syscall.hpp>
#include <unistd.h>

extern "C" long sysconf(int name) {
    switch (name) {
    case _SC_NPROCESSORS_ONLN:
        return xc::cpu_count();
    case _SC_PAGESIZE:
        return xc::page_size;
    case _SC_GETPW_R_SIZE_MAX:
        // Two terminated names, the home prefix, locked marker and login shell.
        return 2 * services::identity::name_size + sizeof("/home/") - 1 + sizeof("*\0/boot/shell");
    case _SC_GETGR_R_SIZE_MAX:
        return -1; // Variable membership has no fixed limit. Preserve errno.
    default:
        return xc::libc::fail(EINVAL);
    }
}
