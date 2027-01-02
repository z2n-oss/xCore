#pragma once
#include "catalog.hpp"
#include "protocol/files.hpp"
#include <xc/text.hpp>

namespace services::fat32 {
// One listener. A positive live() also arms the coalesced last-close hint.
struct Leases {
    void *context{};
    Status bind(abi::ReplyToken token, Handle handle, u64 key);
    Result<bool> live(u64 key);
};

struct Written {
    usize count;
    u64 offset;
};

class FileSystem {
    Volume &volume_;
    Catalog &catalog_;
    Leases leases_;

    Result<OpenRecord *> opened(const Entry &file);
    Status prepare_directory();
    Status detach_path(TextWriter &out, const OpenRecord &file);
    Status write(OpenRecord &file, u64 offset, Bytes data, Mode mode);

  public:
    FileSystem(Volume &volume, Catalog &catalog, Leases leases = {})
        : volume_(volume), catalog_(catalog), leases_(leases) {}

    Status attach();
    Status collect();

    Status sync() { return volume_.sync(); }

    Status open(const char *path, u64 flags, abi::ReplyToken token, Handle lease);
    Result<usize> extent(u64 key);
    Result<usize> read_at(u64 key, u64 offset, u8 *out, usize count);
    Result<Written> write_at(u64 key, u64 offset, Bytes data, bool append);

    static bool visible(const char *path);

    Result<Entry> inspect(const char *path) { return volume_.inspect(path); }

    Result<Entry> next(const char *path, u64 &cursor);

    Result<usize> read(const char *path, u64 offset, void *out, usize count) {
        return volume_.read(path, offset, out, count);
    }

    Status create(const char *path, bool directory) { return volume_.create(path, directory); }

    Status write(const char *path, Bytes data, Mode mode);
    Status remove(const char *path, Kind kind);
    Status rename(const char *from, const char *to);
};
} // namespace services::fat32
