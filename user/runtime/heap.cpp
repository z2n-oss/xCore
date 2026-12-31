#include "heap_lock.hpp"
#include <xc/heap.hpp>
#include <new>
#include <xc/objects.hpp>

constinit xc::Mutex xc::detail::heap_lock;

namespace {
using namespace xc;
constexpr usize minimum = 64;
constexpr unsigned classes = 6;
constexpr usize maximum = minimum << (classes - 1);
static_assert(maximum == page_size / 2);

struct Slab;

struct alignas(16) Header {
    union {
        Slab *owner;
        Header *next;
        u64 base;
    };

    usize length;
};

struct Slab {
    Slab *previous, *next;
    Header *free;
    u32 used, index;
};

static_assert(sizeof(Slab) <= minimum && sizeof(Header) == 16);

Slab *partial[classes];

void push(Slab *slab) {
    auto &first = partial[slab->index];
    slab->previous = nullptr;
    slab->next = first;
    if (first)
        first->previous = slab;
    first = slab;
}

void unlink(Slab *slab) {
    if (slab->previous)
        slab->previous->next = slab->next;
    else
        partial[slab->index] = slab->next;
    if (slab->next)
        slab->next->previous = slab->previous;
}

void *small(usize needed) {
    unsigned index = 0;
    while ((minimum << index) < needed)
        ++index;
    const auto size = minimum << index;
    LockGuard guard(detail::heap_lock);
    if (!partial[index]) {
        auto region = Mapping::allocate(1);
        if (!region || !*region)
            return nullptr;
        auto *slab = ::new (region->data()) Slab{};
        slab->index = index;
        for (usize offset = size; offset < page_size; offset += size) {
            auto *block = reinterpret_cast<Header *>(region->address() + offset);
            block->next = slab->free;
            slab->free = block;
        }
        push(slab);
        (void)region->release(); // The partial slab list now owns this page.
    }
    auto *slab = partial[index];
    auto *block = slab->free;
    slab->free = block->next;
    if (!slab->free)
        unlink(slab);
    ++slab->used;
    block->owner = slab;
    block->length = 0;
    return block + 1;
}

void *required(usize size, usize alignment = alignof(max_align_t)) {
    if (auto *address = allocate_bytes(size, alignment))
        return address;
    // Freestanding programs currently build without exception support.
    exit_process(125);
}
} // namespace

void *xc::allocate_bytes(usize bytes, usize alignment) {
    if (!alignment || (alignment & (alignment - 1)))
        return nullptr;
    if (bytes <= maximum - sizeof(Header) && alignment <= alignof(Header))
        return small(bytes + sizeof(Header));
    alignment = max(alignment, alignof(Header));
    if (alignment > ~usize{} - page_size || bytes > ~usize{} - alignment - page_size)
        return nullptr;
    auto size = align_up(max(bytes, 1) + alignment);
    auto region = Mapping::create({.length = size});
    if (!region || !*region)
        return nullptr;
    auto *address =
        reinterpret_cast<Header *>(align_up(region->address() + sizeof(Header), alignment));
    address[-1].base = region->release();
    address[-1].length = size;
    return address;
}

void xc::free_bytes(void *address) {
    if (!address)
        return;
    auto *block = static_cast<Header *>(address) - 1;
    if (block->length) {
        unmap_range(block->base, block->length);
        return;
    }
    LockGuard guard(detail::heap_lock);
    auto *slab = block->owner;
    if (!slab->free)
        push(slab);
    block->next = slab->free;
    slab->free = block;
    if (!--slab->used) {
        unlink(slab);
        unmap_range(detail::address(slab), page_size);
    }
}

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
