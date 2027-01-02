#pragma once
#include <xc/boot/protocol.hpp>

namespace kernel::vm {
// Permanent, page-aligned and zero-filled. Only the bootstrap processor
// may reserve storage between VM initialization and scheduler launch.
// A failed reservation consumes no virtual addresses or physical frames.
[[nodiscard]] void *boot_storage(xc::usize bytes);

// Check a firmware-assigned range against XCBP and the complete RAM
// inventory before placing an uncached, supervisor-only MMIO window.
// BSP only, after frame arenas are online and before the first user root.
[[nodiscard]] volatile xc::u8 *map_mmio(const xc::boot::Info &info, xc::boot::Range range);
} // namespace kernel::vm
