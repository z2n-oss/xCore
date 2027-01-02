#include <xc/heap.hpp>
#include <xc/memory.hpp>
#include <errno.h>
#include <stdlib.h>

namespace {
void *checked(void *address) {
    if (!address)
        errno = ENOMEM;
    return address;
}
} // namespace

extern "C" {
void *malloc(size_t size) noexcept {
    return checked(xc::allocate_bytes(size));
}

void *calloc(size_t count, size_t size) noexcept {
    size_t bytes{};
    if (__builtin_mul_overflow(count, size, &bytes))
        return checked(nullptr);
    auto *address = malloc(bytes);
    if (address)
        memset(address, 0, bytes);
    return address;
}

void *aligned_alloc(size_t alignment, size_t size) noexcept {
    if (!alignment || (alignment & (alignment - 1)) || size % alignment) {
        errno = EINVAL;
        return nullptr;
    }
    return checked(xc::allocate_bytes(size, alignment));
}

int posix_memalign(void **output, size_t alignment, size_t size) noexcept {
    if (!output || alignment < sizeof(void *) || (alignment & (alignment - 1)))
        return EINVAL;
    auto *p = xc::allocate_bytes(size, alignment);
    if (!p)
        return ENOMEM;
    *output = p;
    return 0;
}

void *realloc(void *pointer, size_t size) noexcept {
    auto *result = xc::resize_bytes(pointer, size);
    return !size && pointer ? result : checked(result);
}

void free(void *pointer) noexcept {
    xc::free_bytes(pointer);
}
}
