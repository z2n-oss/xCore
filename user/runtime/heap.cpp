#include "crt.hpp"
#include "slab.hpp"
#include <xc/heap.hpp>

namespace {
using namespace xc;

constinit crt::SmallBlocks classes[crt::class_count];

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

xc::crt::HeapSnapshot::HeapSnapshot() {
    for (auto &owner : classes)
        owner.mutex.lock();
}

xc::crt::HeapSnapshot::~HeapSnapshot() {
    for (auto i = class_count; i; --i)
        classes[i - 1].mutex.unlock();
}

void *xc::allocate_bytes(usize bytes, usize alignment) {
    if (!alignment || (alignment & (alignment - 1)))
        return nullptr;
    if (bytes > crt::maximum_stride - sizeof(crt::Block) || alignment > alignof(crt::Block))
        return direct(bytes, alignment);
    const auto index = crt::size_class(bytes);
    auto &owner = classes[index];
    LockGuard guard(owner.mutex);
    return owner.take(index);
}

void *xc::resize_bytes(void *address, usize bytes) {
    if (!address)
        return allocate_bytes(bytes);
    if (!bytes) {
        free_bytes(address);
        return nullptr;
    }
    const auto data = detail::address(address);
    const auto &block = *reinterpret_cast<const crt::Block *>(data - sizeof(crt::Block));
    // The caller exclusively owns this slot. A live slot pins its slab
    // and the immutable stride, so this lookup needs no class lock.
    const auto capacity =
        block.length ? block.base + block.length - data
                     : (usize{1} << reinterpret_cast<const crt::Slab *>(align_down(data))->shift) -
                           sizeof(crt::Block);
    if (bytes <= capacity)
        return address;
    auto *replacement = allocate_bytes(bytes);
    if (replacement) {
        memcpy(replacement, address, capacity);
        free_bytes(address);
    }
    return replacement;
}

void xc::free_bytes(void *address) {
    if (!address)
        return;
    auto &block = *reinterpret_cast<crt::Block *>(detail::address(address) - sizeof(crt::Block));
    if (block.length) {
        (void)unmap_range(block.base, block.length);
        return;
    }
    // Follow the private header directly to the size class. Touch the
    // shared page only with the owner lock held.
    auto &owner = *block.owner;
    // Detach the last page while protected. Its private Mapping unmaps
    // on scope exit after the guard releases the partial list.
    Mapping retired;
    {
        LockGuard guard(owner.mutex);
        retired = owner.put(block);
    }
}
