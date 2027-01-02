#include <cctype>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <errno.h>
#include <stdlib.h>
#include <type_traits>

static_assert(std::is_same_v<decltype(std::strchr("ab", 'a')), const char *>);
static_assert(std::is_same_v<decltype(std::memchr(static_cast<void *>(nullptr), 0, 0)), void *>);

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
    if (errno != EAGAIN || result.quot != -3 || result.rem != -1)
        return 1;
    char *end;
    if (std::strtoimax("0b11!", &end, 0) != 3 || *end != '!' || errno != EAGAIN ||
        std::tolower('A') != 'a')
        return 2;
    errno = 0;
    return std::strtoull("184467440737095516160.", &end, 10) == UINT64_MAX && *end == '.' &&
                   errno == ERANGE
               ? cookie + 11
               : 3;
}
