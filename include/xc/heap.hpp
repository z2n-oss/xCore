#pragma once
#include <xc/base.hpp>

namespace xc {
// Explicitly fallible allocation for programs that can handle exhaustion.
void *allocate_bytes(usize bytes, usize alignment = alignof(max_align_t));
void free_bytes(void *address);
} // namespace xc
