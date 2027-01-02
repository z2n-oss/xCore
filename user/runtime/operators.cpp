#include <xc/heap.hpp>
#include <xc/syscall.hpp>
#include <new>

namespace {
using namespace xc;

void *required(usize size, usize alignment = alignof(max_align_t)) {
    if (auto *address = allocate_bytes(size, alignment))
        return address;
    // Freestanding programs currently build without exception support.
    exit_process(125);
}
} // namespace

void *operator new(size_t size) {
    return required(size);
}

void *operator new[](size_t size) {
    return required(size);
}

void *operator new(size_t size, std::align_val_t alignment) {
    return required(size, size_t(alignment));
}

void *operator new[](size_t size, std::align_val_t alignment) {
    return required(size, size_t(alignment));
}

void operator delete(void *address) noexcept {
    xc::free_bytes(address);
}

void operator delete[](void *address) noexcept {
    xc::free_bytes(address);
}

void operator delete(void *address, size_t) noexcept {
    xc::free_bytes(address);
}

void operator delete[](void *address, size_t) noexcept {
    xc::free_bytes(address);
}

void operator delete(void *address, std::align_val_t) noexcept {
    xc::free_bytes(address);
}

void operator delete[](void *address, std::align_val_t) noexcept {
    xc::free_bytes(address);
}

void operator delete(void *address, size_t, std::align_val_t) noexcept {
    xc::free_bytes(address);
}

void operator delete[](void *address, size_t, std::align_val_t) noexcept {
    xc::free_bytes(address);
}

extern "C" [[noreturn]] void __cxa_pure_virtual() {
    __builtin_trap();
}
