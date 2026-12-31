#pragma once
#include "port.hpp"
#include "state.hpp"
#include "sync.hpp"

namespace kernel {
// One endpoint per process. Local participants may only try the claim.
// Ordered control has already drained the participants and can edit directly.
struct Endpoint {
    alignas(64) ClaimLock lock{contention::Group::route};
    Port *listener{};
    alignas(64) index::List<Thread> receivers;
    Mailbox mailbox;
    u64 notifications{};

  private:
    // A polling CPU should not contend on the queue writer's cache line.
    bool incoming_{};

  public:
    bool pending() const { return __atomic_load_n(&incoming_, __ATOMIC_ACQUIRE); }

    void signal() { __atomic_store_n(&incoming_, true, __ATOMIC_RELEASE); }

    // The hint may remain set until a receiver observes an empty mailbox.
    void drained() { __atomic_store_n(&incoming_, false, __ATOMIC_RELEASE); }

    void unbind(Process &owner) {
        if (listener) {
            listener->unbind(owner);
            listener = nullptr;
        }
    }

    void reset() {
        if (listener || receivers.first || mailbox.active.first || mailbox.queued.first ||
            mailbox.waiting)
            panic("retiring a live endpoint");
        notifications = 0;
        incoming_ = false;
    }
};
} // namespace kernel
