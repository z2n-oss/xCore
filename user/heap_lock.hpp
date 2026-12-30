#pragma once
#include <xc/thread.hpp>

namespace xc::detail {
// Shared only by the allocator and the runtime's fork boundary.
[[gnu::visibility("hidden")]] extern Mutex heap_lock;
} // namespace xc::detail
