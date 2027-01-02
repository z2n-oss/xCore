#pragma once
#include <xc/result.hpp>

namespace services::fat32 {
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

namespace media {
constexpr u16 load16(const u8 *p) {
    return u16(p[0]) | (u16(p[1]) << 8);
}

constexpr u32 load32(const u8 *p) {
    return u32(load16(p)) | (u32(load16(p + 2)) << 16);
}

constexpr void store16(u8 *p, u16 value) {
    p[0] = u8(value);
    p[1] = u8(value >> 8);
}

constexpr void store32(u8 *p, u32 value) {
    store16(p, u16(value));
    store16(p + 2, u16(value >> 16));
}

inline constexpr usize bulk = page_size / sector_size;
using Sector = u8[sector_size];
inline constexpr u8 zeros[page_size]{};

struct Chain {
    u32 last{}, count{};
};

// A verified prefix ends at a logical cluster of one open file. It does
// not certify the next link, the length of the chain or file authority.
struct ChainPoint {
    u64 revision{};
    u32 index{}, cluster{};
};

class Disk {
    SectorIO &io_;
    u32 fat_{}, stride_{}, data_{}, total_{}, clusters_{}, root_{}, per_cluster_{};
    u32 info_{}, backup_{}, free_{}, hint_{}, serial_{};
    Status error_{Status::unavailable};
    bool dirty_{}, read_only_{true};

    // A single FAT sector is the unit of traversal and mirrored update.
    Sector window_;
    u32 index_{UINT32_MAX};
    u64 revision_{1};

    bool current(ChainPoint point) const { return revision_ && point.revision == revision_; }

    // Existing prefixes survive extension. Cutting a link or retiring
    // storage invalidates all prefixes, including cross-linked imports.
    // A wrapped revision safely disables reuse for this mount.
    void changed() {
        if (revision_)
            ++revision_;
    }

    Status select(u32 index);
    Status publish();
    Status flags(bool clean);
    Status scan(u8 media);
    Status find_free();

  public:
    explicit Disk(SectorIO &io) : io_(io) {}

    Status mount();
    Status begin();
    Status sync();

    Status status() const { return error_; }

    bool dirty() const { return dirty_; }

    bool read_only() const { return read_only_; }

    bool valid(u32 cluster) const { return cluster >= 2 && cluster - 2 < clusters_; }

    u32 serial() const { return serial_; }

    u32 root() const { return root_; }

    u32 sectors() const { return per_cluster_; }

    u32 available() const { return free_; }

    u32 bytes() const { return per_cluster_ * sector_size; }

    u32 lba(u32 cluster) const { return data_ + (cluster - 2) * per_cluster_; }

    Status fail(Status status = Status::bad_image);
    Status read(u32 lba, void *buffer, usize count = 1);
    Status write(u32 lba, const void *buffer, usize count = 1);
    Result<u32> next(u32 cluster);

    ChainPoint point(u32 index, u32 cluster) const { return {revision_, index, cluster}; }

    Result<u32> skip(u32 first, u32 count, ChainPoint position = {});
    Result<Chain> chain(u32 first, ChainPoint position = {});
    Result<u32> allocate(u32 count, bool clear);
    Status connect(u32 cluster, u32 next);
    Status release(u32 first);
};
} // namespace media
} // namespace services::fat32
