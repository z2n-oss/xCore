#include <errno.h>

extern "C" int *__xc_errno() noexcept {
    static constinit thread_local int value;
    return &value;
}
