#pragma once
#include "port.hpp"
#include "state.hpp"
#include "sync.hpp"

namespace kernel {
// One endpoint per process. Its gate serializes delivery and consumption.
struct Endpoint {
    Port *listener{};
    alignas(64) index::List<Thread> receivers;
    Mailbox mailbox;
    u64 notifications{};
    bool lease_expired{};

  private:
    // An unclaimed poll may read the hint, never the mailbox links.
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
            lease_expired = false;
        }
    }

    void reset() {
        if (listener || receivers.first || mailbox.active.first || mailbox.unread ||
            mailbox.waiting)
            panic("retiring a live endpoint");
        notifications = 0;
        lease_expired = false;
        incoming_ = false;
    }
};
} // namespace kernel
