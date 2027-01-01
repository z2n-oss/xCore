#pragma once
#include "identity.hpp"
#include <xc/abi.hpp>

namespace kernel {
using namespace xc;

struct Owner {
    ProcessGate *gate{};
    constexpr Owner() = default;

    explicit constexpr Owner(ProcessGate &gate) : gate(&gate) {}

    explicit Owner(const Process &process);
    bool operator==(const Owner &) const = default;
};

struct InitialOwners {
    Owner caller, peer;
    LocalReaders::Lane *lane{};

    static InitialOwners local(Owner owner, unsigned cpu) {
        InitialOwners group(owner);
        group.lane = &(*owner.gate->local)[cpu];
        return group;
    }

    constexpr InitialOwners(Owner first, Owner second = {}) : caller(first), peer(second) {}
};

// A submission can name one other process per entry. Teardown and
// address wakes consume successive bounded prefixes. These keys always
// point to permanent directory cells, never to the replaceable payload.
class Owners {
  protected:
    static constexpr unsigned capacity = abi::depth + 1;
    ProcessGate *keys_[capacity];
    unsigned size_{};

  public:
    unsigned size() const { return size_; }

    bool full() const { return size_ == capacity; }

    bool contains(Owner owner) const {
        for (unsigned i = 0; i < size_; ++i)
            if (keys_[i] == owner.gate)
                return true;
        return !owner.gate;
    }
};

// A pinned caller may start with a local read and claim its endpoint
// later. All other entries hold endpoint claims. A failed extension
// leaves the original claims intact and never waits.
class [[nodiscard]] Participation final : public Owners {
    LocalReaders::Lane *lane_{};

    void reset() {
        while (size_ > 1)
            keys_[--size_]->route.unlock();
        if (!size_)
            return;
        if (lane_) {
            lane_->leave();
            lane_ = nullptr;
        } else {
            keys_[0]->route.unlock();
        }
        size_ = 0;
    }

  public:
    explicit Participation(InitialOwners owners) {
        if (owners.lane) {
            if (owners.caller.gate->enter(*owners.lane)) {
                lane_ = owners.lane;
                keys_[size_++] = owners.caller.gate;
            }
        } else if (owners.caller.gate && owners.caller.gate->try_route()) {
            keys_[size_++] = owners.caller.gate;
            if (owners.peer.gate && owners.peer != owners.caller && !extend(owners.peer))
                reset();
        }
    }

    Participation(const Participation &) = delete;
    Participation &operator=(const Participation &) = delete;

    ~Participation() { reset(); }

    explicit operator bool() const { return size_ != 0; }

    // The executing sender can read the binding with a local pin.
    // Take both endpoints in server-first order in either direction.
    [[nodiscard]] bool claim_caller() {
        if (!lane_ || !keys_[0]->try_route())
            return false;
        lane_->leave();
        lane_ = nullptr;
        return true;
    }

    [[nodiscard]] bool extend(Owner owner) {
        if (contains(owner))
            return true;
        if (!size_ || full() || !owner.gate->try_route())
            return false;
        keys_[size_++] = owner.gate;
        return true;
    }
};
} // namespace kernel
