#include "error.hpp"
#include <xc/syscall.hpp>
#include <unistd.h>

extern "C" long sysconf(int name) {
    switch (name) {
    case _SC_NPROCESSORS_ONLN:
        return xc::cpu_count();
    case _SC_PAGESIZE:
        return xc::page_size;
    default:
        return xc::libc::fail(EINVAL);
    }
}
