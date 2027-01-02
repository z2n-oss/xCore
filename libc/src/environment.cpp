#include "environment.hpp"
#include "error.hpp"
#include <xc/ownership.hpp>
#include <stdint.h>
#include <stdlib.h>

namespace {
using xc::libc::fail;
using xc::libc::env::Name;

// An owned string can reappear in a caller-provided vector, even as
// a substring. Never derive an allocation header from a borrowed entry.
struct Copy {
    Copy *next;
    size_t bytes;

    char *text() { return reinterpret_cast<char *>(this + 1); }

    bool contains(const char *entry) {
        return reinterpret_cast<uintptr_t>(entry) - reinterpret_cast<uintptr_t>(text()) < bytes;
    }

    bool referenced() {
        for (char **p = environ; *p; ++p)
            if (contains(*p))
                return true;
        return false;
    }
};

// POSIX requires writers to exclude other environment users. The vector
// and owned strings are ordinary process memory and follow fork's COW.
Copy *copies{};
char **table{};
size_t capacity{};

void reclaim(char *removed) {
    auto **link = &copies;
    while (auto *copy = *link) {
        if ((!removed || copy->contains(removed)) && !copy->referenced()) {
            *link = copy->next;
            free(copy);
            if (removed)
                return;
        } else {
            link = &copy->next;
        }
    }
}

// Make a writable array with room for the requested slot and terminator.
// Keep even a borrowed array intact if allocation fails.
bool prepare(size_t index) {
    if (table && table == environ && index + 1 < capacity)
        return true;
    size_t count = index;
    while (environ && environ[count])
        ++count;
    constexpr size_t limit = SIZE_MAX / sizeof(char *);
    if (count > limit - 2)
        return false;
    const size_t slots = count < limit / 2 ? 2 * (count + 1) : count + 2;
    auto **next = static_cast<char **>(malloc(slots * sizeof(char *)));
    if (!next)
        return false;
    if (count)
        memcpy(next, environ, count * sizeof(char *));
    next[count] = nullptr;
    free(table);
    environ = table = next;
    capacity = slots;
    return true;
}

int install(size_t index, char *entry) {
    const bool imported = environ != table;
    if (!prepare(index))
        return fail(ENOMEM);
    auto *old = table[index];
    table[index] = entry;
    if (!old)
        table[index + 1] = nullptr;
    if (imported || old)
        reclaim(imported ? nullptr : old);
    return 0;
}
} // namespace

extern "C" {
int setenv(const char *name, const char *value, int overwrite) noexcept {
    const Name key{name};
    if (!key.valid() || !value)
        return fail(EINVAL);
    const auto index = key.find();
    if (!overwrite && environ && environ[index])
        return 0;

    // Both inputs may point into the entry being replaced.
    const size_t length = strlen(value);
    size_t size{};
    if (__builtin_add_overflow(key.length, length, &size) ||
        __builtin_add_overflow(size, sizeof(Copy) + 2, &size))
        return fail(ENOMEM);
    xc::UniqueResource<Copy *, free> copy{static_cast<Copy *>(malloc(size))};
    if (!copy)
        return fail(ENOMEM);
    copy->bytes = size - sizeof(Copy);
    char *entry = copy->text();
    memcpy(entry, key.text, key.length);
    entry[key.length] = '=';
    memcpy(entry + key.length + 1, value, length + 1);
    if (install(index, entry))
        return -1;
    copy->next = copies;
    copies = copy.release();
    return 0;
}

int putenv(char *entry) noexcept {
    const Name key{entry};
    if (!key.length || entry[key.length] != '=')
        return fail(EINVAL);
    return install(key.find(), entry);
}

int unsetenv(const char *name) noexcept {
    const Name key{name};
    if (!key.valid())
        return fail(EINVAL);
    const size_t index = key.find();
    if (!environ || !environ[index])
        return 0;
    if (!index && !environ[1])
        return clearenv();
    bool sweep = table != environ;
    if (!prepare(index))
        return fail(ENOMEM);
    char *old = table[index];
    size_t write = index;
    for (size_t read = index + 1; table[read]; ++read) {
        if (key.matches(table[read]))
            sweep = true;
        else
            table[write++] = table[read];
    }
    table[write] = nullptr;
    reclaim(sweep ? nullptr : old);
    return 0;
}

int clearenv() noexcept {
    environ = xc::libc::env::empty;
    free(table);
    table = nullptr;
    capacity = 0;
    reclaim(nullptr);
    return 0;
}
}
