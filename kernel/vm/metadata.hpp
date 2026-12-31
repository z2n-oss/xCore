#pragma once
#include "frames.hpp"

namespace kernel::vm {
// Registry metadata may grow under its ordered writer. The frame
// allocator takes only a leaf arena lock, does not enter an address
// space and never waits for a translation invalidation.
[[nodiscard]] u64 metadata_frame();
void release_metadata(u64 pa);
using MetadataFrame = UniqueResource<u64, release_metadata>;
} // namespace kernel::vm
