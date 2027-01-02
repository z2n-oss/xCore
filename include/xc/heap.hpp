#pragma once
#include <xc/base.hpp>

namespace xc {
// Explicitly fallible allocation for programs that can handle exhaustion.
void *allocate_bytes(usize bytes, usize alignment = alignof(max_align_t));
// On growth failure the original allocation remains live.
[[nodiscard]] void *resize_bytes(void *address, usize bytes);
void free_bytes(void *address);
} // namespace xc
