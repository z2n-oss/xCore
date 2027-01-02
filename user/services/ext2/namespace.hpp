#pragma once
#include "catalog.hpp"
#include "services/files/canonical.hpp"
#include "protocol/credentials.hpp"
#include "protocol/files.hpp"

namespace services::ext2 {
struct Opened {
    Inode node;
    bool created;
};

// One request borrows its verified credentials and the single volume owner.
// The caller publishes any lease and checkpoints only after a complete edit.
class Namespace {
    Disk &disk_;
    Catalog &catalog_;
    const identity::Credentials &actor_;
    bool maintenance_;
    Directory dir_;

    // A missing last component still has a checked parent. Missing prefixes
    // are errors. Entry edits never follow a link in the last component.
    enum class Final { follow, inspect, entry, home };

    struct Place {
        Inode parent, node;
        char name[256]{};
        bool trailing{};
    };

    Result<Place> resolve(const char *path, Final final, fs::Canonical *directory = nullptr);
    Status editable(const Place &place) const;
    Result<Inode> create(Place &place, u16 mode, u32 uid, u32 gid, Bytes target = {});
    Status detachable(const Place &place);
    Status detach(Place &place, const Inode *replacement);
    Status ancestry(const Inode &source, Inode parent);

  public:
    Namespace(Disk &disk, Catalog &catalog, const identity::Credentials &actor,
              bool maintenance = false)
        : disk_(disk), catalog_(catalog), actor_(actor), maintenance_(maintenance), dir_(disk) {}

    Result<Inode> lookup(const char *absolute, bool follow = true);
    Status enter(const char *absolute, fs::Canonical &directory);
    Result<Opened> open(const char *path, u64 options);
    Status mkdir(const char *path, u16 requested = 0755);
    Status chmod(const char *path, u64 requested);
    Status link(const char *source, const char *destination);
    Status symlink(const char *raw_target, const char *destination);
    Status rename(const char *source, const char *destination);
    Status remove(const char *path, FileOp op);
    Status home(const char *absolute, u32 uid, u32 gid);
};
} // namespace services::ext2
