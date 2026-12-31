#pragma once
#include <xc/base.hpp>

namespace kernel::vm {
// Permanent, page-aligned and zero-filled. Only the bootstrap processor
// may reserve storage between VM initialization and scheduler launch.
// A failed reservation consumes no virtual addresses or physical frames.
[[nodiscard]] void *boot_storage(xc::usize bytes);
} // namespace kernel::vm
