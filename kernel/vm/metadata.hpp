#pragma once
#include "frames.hpp"

namespace kernel::vm {
// The frame allocator takes only a leaf arena lock, does not enter
// an address space and never waits for a translation invalidation.
[[nodiscard]] u64 metadata_frame();
void release_metadata(u64 pa);
using MetadataFrame = UniqueResource<u64, release_metadata>;

template <class T>
using MetadataPool = Pool<T, PoolMode::private_space, metadata_frame, release_metadata>;

template <class T>
using SharedMetadataPool = Pool<T, PoolMode::per_cpu, metadata_frame, release_metadata>;

struct Metadata {
    static constexpr auto allocate = metadata_frame;
    static constexpr auto release = release_metadata;

    static u64 *data(u64 pa) { return direct<u64>(pa); }

    struct Batch {
        void add(u64 pa) { release_metadata(pa); }
    };
};
} // namespace kernel::vm
