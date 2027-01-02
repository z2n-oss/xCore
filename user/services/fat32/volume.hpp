#pragma once
#include "disk.hpp"

namespace services::fat32 {
using namespace xc;
inline constexpr usize name_size = 255 * 3 + 1; // UTF-8 bytes for 255 UTF-16 code units and NUL.

// A directory locator for revalidation, never an authority or generation.
// Rename can move the short entry. A deleted slot can be reused.
struct Reference {
    u32 parent{}, slot{}, first{};
    u32 bytes{};
    u8 checksum{}, preceding{};

    constexpr u64 position() const { return (u64(parent) << 32) | slot; }

    constexpr bool operator==(const Reference &) const = default;
};

struct Moved {
    Reference source{}, preserved{};
};

struct Entry {
    Reference reference;
    u32 size{};
    bool directory{}, read_only{}, hidden{};
    char name[name_size]{};
};

enum class Kind { file, directory, any };
enum class Mode { replace, append, at };

class Volume {
  public:
    explicit Volume(SectorIO &io) : disk_(io) {}

    Volume(const Volume &) = delete;
    Volume &operator=(const Volume &) = delete;

    // One owner serializes requests. Dirty media mounts read-only.
    Status mount() { return disk_.mount(); }

    Status sync() { return disk_.sync(); }

    Status status() const { return disk_.status(); }

    u32 serial() const { return disk_.serial(); }

    bool dirty() const { return disk_.dirty(); }

    bool read_only() const { return disk_.read_only(); }

    void set_time(i64 seconds);

    // Paths are absolute within the volume. A zero cursor starts a list.
    // End of directory is a successful empty entry with cursor reset to zero.
    Result<Entry> inspect(const char *path);
    Result<Entry> next(const char *path, u64 &cursor);
    Status create(const char *path, bool directory = false, bool hidden = false);
    Status remove(const char *path, Kind kind = Kind::file);
    // A preserved target is relocated in the same edit, after preflight.
    Status rename(const char *from, const char *to, const char *preserve = nullptr,
                  Moved *out = nullptr);
    Result<usize> read(const char *path, u64 offset, void *buffer, usize size);
    Result<usize> write(const char *path, u64 offset, Bytes data, Mode mode = Mode::at);

    // A live handle follows moves without reconstructing a path.
    Status validate(Reference where);
    Status remove(Reference where);
    Result<usize> read(Reference where, media::ChainPoint &point, u64 offset, void *buffer,
                       usize size);
    Result<usize> write(Reference &where, media::ChainPoint &point, u64 offset, Bytes data,
                        Mode mode);

  private:
    media::Disk disk_;
    u32 timestamp_{0x00210000}; // 1980-01-01 until the UTC clock is available.
};
} // namespace services::fat32
