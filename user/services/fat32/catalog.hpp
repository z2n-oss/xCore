#pragma once
#include "services/files/backing.hpp"
#include "services/files/order.hpp"
#include "volume.hpp"

namespace services::fat32 {
// A lease names one independent open. The separate object entry follows
// a file through in-place truncation, rename, replacement and final close.
struct OpenRecord {
    enum State : u64 { vacant, grant, linked, detached, interrupted };

    struct Lease {
        u64 object, rights;
    };

    u64 state{}, id{};

    // A grant holds authority. Only its target file walks a chain.
    union {
        media::ChainPoint point{};
        Lease lease;
    };

    Reference where{};

    // Rebuilt after process loss. Never trust retained links or counts.
    u64 references{};
    fs::Links identity{}, location{};

    u64 key() const { return id; }

    u64 position() const { return where.position(); }

    void publish(State next) { __atomic_exchange_n(&state, next, __ATOMIC_ACQ_REL); }
};

// One writer owns the exclusive region for the lifetime of the mount.
// Each service restart rebuilds the two indexes without looking at disk
// paths or scanning sparse holes.
class Catalog {
    struct Header;
    struct Page;
    fs::Backing memory_;
    u64 resident_{}, partial_{}, objects_{}, locations_{};

    Header &header() const;
    Page &page(u64 offset) const;
    u64 offset(const void *item) const;
    auto pages();

    auto locations() {
        return fs::Ordered<OpenRecord, &OpenRecord::position>(memory_.base, locations_,
                                                              offsetof(OpenRecord, location));
    }

    auto objects() {
        return fs::Ordered<OpenRecord, &OpenRecord::key>(memory_.base, objects_,
                                                         offsetof(OpenRecord, identity));
    }

    void admit(Page &page);
    void unlink(Page &page);
    Status recover(Page &page);

  public:
    explicit Catalog(fs::Backing memory) : memory_(memory) {}

    Catalog(const Catalog &) = delete;
    Catalog &operator=(const Catalog &) = delete;

    Status attach(u32 volume);
    u32 private_cluster() const;
    void private_cluster(u32 cluster);
    Result<OpenRecord *> reserve();
    void release(OpenRecord &row);
    void activate(OpenRecord &grant, OpenRecord &file, u64 rights);

    // Mark affected identities interrupted before the first disk edit.
    // Reinstall only after success or a proven non-mutating failure.
    void suspend(OpenRecord &file);
    void publish(OpenRecord &file, Reference where, OpenRecord::State kind);
    Result<OpenRecord *> lookup(Reference where);
    Result<OpenRecord *> access(u64 key, u64 rights = 0);

    OpenRecord *nth(u64 rank) { return objects().nth(rank); }
};
} // namespace services::fat32
