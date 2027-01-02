#pragma once
#include "index/key_tree.hpp"
#include "sync.hpp"
#include <xc/result.hpp>

namespace kernel {
struct ServiceLease;
struct Port;
struct Process;

// The table is private to one stable service port. A live handle pins its
// group and an indexed group pins the port across listener replacement.
class LeaseBook {
    friend class LeaseReleases;
    TicketLock lock_{contention::Group::handles};
    index::KeyTree<ServiceLease> entries_;

    ServiceLease *attach(Port &port, u64 key);

  public:
    static void initialize(unsigned cpus);
    static void retain(ServiceLease &lease);

    // Called under the client's and listener's process gates.
    [[nodiscard]] static Result<u64> resolve(Port &listener, Process &client, Handle handle,
                                             u64 bind_key);
    [[nodiscard]] bool watch(u64 key, u64 listener);
};

// A watched last drop uses the retired node as its work item. Drain after
// releasing the client gate. Delivery never has to allocate or acquire an
// unrelated process gate under the index lock.
class LeaseReleases {
    ServiceLease *pending_{};

  public:
    LeaseReleases() = default;
    LeaseReleases(const LeaseReleases &) = delete;
    LeaseReleases &operator=(const LeaseReleases &) = delete;

    ~LeaseReleases() { drain(); }

    void drop(ServiceLease &lease);

    explicit operator bool() const { return pending_ != nullptr; }

    void drain();
};
} // namespace kernel
