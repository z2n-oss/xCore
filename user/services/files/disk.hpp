#pragma once
#include <xc/result.hpp>

namespace services::fs {
using namespace xc;
inline constexpr usize sector_size = 512;

// The service and the host test each supply a concrete transport. Counts
// are in logical sectors. The caller retains buffers until completion.
struct SectorIO {
    void *context{};
    u64 sectors{};
    bool read_only{};

    Status read(u64 lba, void *buffer, usize count = 1);
    Status write(u64 lba, const void *buffer, usize count = 1);
    Status flush();
};
} // namespace services::fs
