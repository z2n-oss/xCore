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
// Only a guard may grant coverage. Borrow the live set by reference so
// it follows extensions and cannot be copied past the guard's lifetime.
class Owners {
    friend class Participation;
    friend class TaskGuard;

    Owners() = default;
    static constexpr unsigned capacity = abi::depth + 1;
    ProcessGate *keys_[capacity];
    unsigned size_{};

    void push(ProcessGate *gate) { keys_[size_++] = gate; }

    ProcessGate *pop() { return keys_[--size_]; }

    ProcessGate *operator[](unsigned i) const { return keys_[i]; }

  public:
    Owners(const Owners &) = delete;
    Owners &operator=(const Owners &) = delete;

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
class [[nodiscard]] Participation final {
    Owners held_;
    LocalReaders::Pin lane_;

    void reset() {
        while (held_.size() > 1)
            held_.pop()->route.unlock();
        if (held_.size()) {
            auto *caller = held_.pop();
            if (lane_)
                lane_.reset();
            else
                caller->route.unlock();
        }
    }

  public:
    explicit Participation(const InitialOwners &owners) {
        if (owners.lane) {
            lane_ = owners.caller.gate->enter(*owners.lane);
            if (lane_)
                held_.push(owners.caller.gate);
        } else if (owners.caller.gate && owners.caller.gate->try_route()) {
            held_.push(owners.caller.gate);
            if (owners.peer.gate && owners.peer != owners.caller && !extend(owners.peer))
                reset();
        }
    }

    Participation(const Participation &) = delete;
    Participation &operator=(const Participation &) = delete;

    ~Participation() { reset(); }

    explicit operator bool() const { return held_.size() != 0; }

    const Owners &owners() const { return held_; }

    bool full() const { return held_.full(); }

    // The executing sender can read the binding with a local pin.
    // Take both endpoints in server-first order in either direction.
    [[nodiscard]] bool claim_caller() {
        if (!lane_ || !held_[0]->try_route())
            return false;
        lane_.reset();
        return true;
    }

    [[nodiscard]] bool extend(Owner owner) {
        if (held_.contains(owner))
            return true;
        if (!held_.size() || held_.full() || !owner.gate->try_route())
            return false;
        held_.push(owner.gate);
        return true;
    }
};
} // namespace kernel
