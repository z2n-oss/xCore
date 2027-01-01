#pragma once
#include "owners.hpp"

namespace kernel {
void task_wait();

// Only stable keys participate in reservation. No process payload may
// be used until the entire transaction has excluded earlier readers.
class [[nodiscard]] TaskGuard final : public Owners {
    struct Plan {
        ProcessGate *keys[capacity];
        unsigned size{};

        void include(Owner owner) {
            if (!owner.gate)
                return;
            unsigned i = size;
            while (i && reinterpret_cast<usize>(keys[i - 1]) > reinterpret_cast<usize>(owner.gate))
                --i;
            if (i && keys[i - 1] == owner.gate)
                return;
            if (size == capacity)
                panic("unbounded owner transaction");
            for (unsigned j = size++; j > i; --j)
                keys[j] = keys[j - 1];
            keys[i] = owner.gate;
        }
    };

    ProcessGate *reserve(const Plan &plan, ProcessGate *held = nullptr) {
        for (unsigned i = 0; i < plan.size; ++i) {
            auto *gate = plan.keys[i];
            if (gate == held)
                continue;
            if (!gate->access.try_lock())
                return gate;
            keys_[size_++] = gate;
        }
        return nullptr;
    }

    void enqueue(ProcessGate &gate) {
        gate.access.lock(task_wait);
        keys_[size_++] = &gate;
    }

    void claim(const Plan &plan) {
        reset();
        if (auto *busy = reserve(plan)) {
            // Join the busy queue alone. Waiting for the entire queue
            // to empty could starve behind a continuous stream of writers.
            reset();
            enqueue(*busy);
            if (reserve(plan, busy)) {
                // Multiple contended owners. Stop speculating and reserve
                // in strictly increasing order. No opposing cycle is possible.
                reset();
                for (unsigned i = 0; i < plan.size; ++i)
                    enqueue(*plan.keys[i]);
            }
        }
        // Only now wait for readers. Overlapping readers cannot replace
        // each other once all the writer tickets are visible.
        for (unsigned i = 0; i < size_; ++i)
            keys_[i]->drain(task_wait);
    }

  public:
    TaskGuard() = default;

    explicit TaskGuard(Owner owner) { acquire(owner); }

    TaskGuard(const TaskGuard &) = delete;
    TaskGuard &operator=(const TaskGuard &) = delete;

    ~TaskGuard() { reset(); }

    explicit operator bool() const { return size_ != 0; }

    void reset() {
        while (size_)
            keys_[--size_]->access.unlock();
    }

    // A sender can defer notification instead of waiting for a busy receiver.
    [[nodiscard]] bool try_acquire(Owner owner) {
        if (size_ || !owner.gate || !owner.gate->try_lock())
            return false;
        keys_[size_++] = owner.gate;
        return true;
    }

    void acquire(Owner owner) {
        if (owner.gate && contains(owner)) {
            for (unsigned i = 0; i < size_; ++i)
                if (keys_[i] != owner.gate)
                    keys_[i]->access.unlock();
            keys_[0] = owner.gate;
            size_ = 1;
            return;
        }
        reset();
        if (owner.gate) {
            enqueue(*owner.gate);
            owner.gate->drain(task_wait);
        }
    }

    // The caller must revalidate any borrowed references after this call.
    void acquire(Owner owner, Owner peer) {
        if (!peer.gate || owner == peer)
            return acquire(owner);
        if (!owner.gate)
            return acquire(peer);
        if (contains(owner) && contains(peer))
            return;
        if (size_ == 1 && keys_[0] == owner.gate && peer.gate->try_lock()) {
            keys_[size_++] = peer.gate;
            return;
        }
        Plan plan;
        plan.include(owner);
        plan.include(peer);
        claim(plan);
    }

    // Reread links once after dropping the caller. A listener can rebind
    // during the wait, and an old TID can point at an unrelated gate.
    // Never chase further replacements. Validate each item at commit.
    template <class F> void gather(Owner primary, F scan) {
        acquire(primary);
        const auto discover = [&] {
            Plan plan;
            plan.include(primary);
            bool covered = true;
            scan([&](Owner peer) {
                plan.include(peer);
                covered &= contains(peer);
            });
            if (!covered)
                claim(plan);
            return !covered;
        };
        if (discover())
            discover();
    }

    template <class F> decltype(auto) unlocked(Owner resume, F work) {
        reset();
        ScopeExit restore{[&] { acquire(resume); }};
        return work();
    }
};
} // namespace kernel
