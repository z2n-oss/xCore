#include "environment.hpp"
#include <stdlib.h>

extern "C" char *getenv(const char *name) noexcept {
    const xc::libc::env::Name key{name};
    if (!key.valid() || !environ)
        return nullptr;
    auto *entry = environ[key.find()];
    return entry ? entry + key.length + 1 : nullptr;
}
