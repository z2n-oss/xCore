#include "crt.hpp"
#include "slab.hpp"
#include <xc/heap.hpp>

namespace {
using namespace xc;

constinit Mutex heap_lock;
constinit crt::SmallBlocks slabs;

void *direct(usize bytes, usize alignment) {
    alignment = max(alignment, alignof(crt::Block));
    if (alignment > ~usize{} - page_size || bytes > ~usize{} - alignment - page_size)
        return nullptr;
    const auto size = align_up(max(bytes, 1) + alignment);
    auto region = Mapping::create({.length = size});
    if (!region || !*region)
        return nullptr;
    const auto address = align_up(region->address() + sizeof(crt::Block), alignment);
    // Transfer the whole mapping to the inline header. Free copies the
    // two words into the unmap call before the header itself disappears.
    auto *header = reinterpret_cast<void *>(address - sizeof(crt::Block));
    ::new (header) crt::Block{.base = region->release(), .length = size};
    return reinterpret_cast<void *>(address);
}
} // namespace

LockGuard xc::crt::lock_heap() {
    return LockGuard{heap_lock};
}

void *xc::allocate_bytes(usize bytes, usize alignment) {
    if (!alignment || (alignment & (alignment - 1)))
        return nullptr;
    if (bytes > crt::maximum_stride - sizeof(crt::Block) || alignment > alignof(crt::Block))
        return direct(bytes, alignment);
    const auto index = crt::size_class(bytes);
    LockGuard guard(heap_lock);
    return slabs.take(index);
}

void xc::free_bytes(void *address) {
    if (!address)
        return;
    auto &block = *reinterpret_cast<crt::Block *>(detail::address(address) - sizeof(crt::Block));
    if (block.length) {
        (void)unmap_range(block.base, block.length);
        return;
    }
    LockGuard guard(heap_lock);
    slabs.put(block);
}
