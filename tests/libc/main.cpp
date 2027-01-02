#include <errno.h>
#include <stdlib.h>

#if !__STDC_HOSTED__
#error Hosted C++ required
#endif

namespace {
struct Startup {
    Startup() { errno = EAGAIN; }
};

Startup installed;
thread_local int cookie = 32;
} // namespace

int main() {
    auto result = div(-10L, 3L);
    return errno == EAGAIN && result.quot == -3 && result.rem == -1 ? cookie + 11 : 1;
}
