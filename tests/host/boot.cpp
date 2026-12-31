#include "vm/boot.hpp"
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace kernel::vm {
// The host keeps these arrays for the lifetime of its simulated boot.
// Setup happens before starting workers, just as it does on the BSP.
void *boot_storage(xc::usize bytes) {
    using Allocation = std::unique_ptr<void, decltype(&std::free)>;
    static std::vector<Allocation> allocations;
    const auto size = xc::align_up(bytes);
    if (!bytes || size < bytes)
        return nullptr;
    Allocation block(std::aligned_alloc(xc::page_size, size), &std::free);
    if (!block)
        return nullptr;
    auto *data = std::memset(block.get(), 0, size);
    allocations.push_back(std::move(block));
    return data;
}
} // namespace kernel::vm
