#pragma once
#include "identity.hpp"
#include <xc/abi.hpp>

namespace kernel {
using namespace xc;

// A gate is part of the permanent directory, not the disposable task.
// Covering it protects a binding. Recheck the identity after admission.
struct ProcessGate {
    TaskId name{};
    Process *object{};
    ProcessGate *next{};
    u32 closed{};
};

struct Owner {
    ProcessGate *gate{};
    constexpr Owner() = default;

    explicit constexpr Owner(ProcessGate &gate) : gate(&gate) {}

    explicit Owner(const Process &process);
    bool operator==(const Owner &) const = default;
};

struct InitialOwners {
    Owner caller, peer;

    constexpr InitialOwners(Owner first, Owner second = {}) : caller(first), peer(second) {}
};

struct AllOwners {};

inline constexpr AllOwners all_owners{};

// A non-preemptible operation owns one CPU row. The short path can
// admit a caller and one distinct destination per submission. Larger
// shared wakes and arbitrary teardown use the unbounded writer path.
template <unsigned N> class Admission {
    static constexpr unsigned capacity = abi::depth + 1;

    struct alignas(64) Row {
        unsigned count{};
        ProcessGate *keys[capacity]{};

        bool intersects(bool all) const {
            const auto n = __atomic_load_n(&count, __ATOMIC_SEQ_CST);
            if (all)
                return n != 0;
            for (unsigned i = 0; i < n; ++i) {
                // A later publication can replace an old key only after
                // the previous operation has released all its claims.
                auto *key = __atomic_load_n(&keys[i], __ATOMIC_ACQUIRE);
                if (__atomic_load_n(&key->closed, __ATOMIC_RELAXED))
                    return true;
            }
            return false;
        }
    };

    alignas(64) u32 all_{};
    ProcessGate *closed_{};
    Row rows_[N]{};

  public:
    class [[nodiscard]] Participant {
        Admission &domain_;
        Row &row_;
        unsigned count_{};

        bool publish(unsigned n) {
            // The writer sees the new count or this CPU sees the gate.
            // An extension preserves its old prefix even on refusal.
            __atomic_store_n(&row_.count, n, __ATOMIC_SEQ_CST);
            bool ok = !__atomic_load_n(&domain_.all_, __ATOMIC_SEQ_CST);
            for (unsigned i = count_; ok && i < n; ++i)
                ok = !__atomic_load_n(&row_.keys[i]->closed, __ATOMIC_SEQ_CST);
            if (ok)
                count_ = n;
            else
                __atomic_store_n(&row_.count, count_, __ATOMIC_RELEASE);
            return ok;
        }

      public:
        Participant(Admission &domain, unsigned cpu, InitialOwners owners)
            : domain_(domain), row_(domain.rows_[cpu]) {
            auto *first = owners.caller.gate;
            auto *peer = owners.peer.gate;
            if (!first)
                return;
            __atomic_store_n(&row_.keys[0], first, __ATOMIC_RELEASE);
            const bool pair = peer && peer != first;
            if (pair)
                __atomic_store_n(&row_.keys[1], peer, __ATOMIC_RELEASE);
            (void)publish(1 + pair);
        }

        Participant(const Participant &) = delete;
        Participant &operator=(const Participant &) = delete;

        ~Participant() {
            if (count_)
                __atomic_store_n(&row_.count, 0, __ATOMIC_RELEASE);
        }

        explicit operator bool() const { return count_ != 0; }

        unsigned size() const { return count_; }

        bool full() const { return count_ == capacity; }

        bool contains(Owner owner) const {
            for (unsigned i = 0; i < count_; ++i)
                if (row_.keys[i] == owner.gate)
                    return true;
            return !owner.gate;
        }

        [[nodiscard]] bool extend(Owner more) {
            if (contains(more))
                return true;
            if (!count_ || full())
                return false;
            __atomic_store_n(&row_.keys[count_], more.gate, __ATOMIC_RELEASE);
            return publish(count_ + 1);
        }
    };

    // Only the ordered writer may build, drain and release this list.
    // Marking under a bucket claim cannot wait. Drain after dropping it.
    bool contains(Owner owner) const { return !owner.gate || all_ || owner.gate->closed; }

    bool mark(Owner owner) {
        if (contains(owner))
            return false;
        auto &gate = *owner.gate;
        gate.next = closed_;
        closed_ = &gate;
        __atomic_store_n(&gate.closed, 1, __ATOMIC_SEQ_CST);
        return true;
    }

    bool mark(AllOwners) {
        if (all_)
            return false;
        __atomic_store_n(&all_, 1, __ATOMIC_SEQ_CST);
        return true;
    }

    template <class F> void drain(F wait) {
        for (auto &row : rows_) {
            bool first = true;
            while (row.intersects(all_)) {
                wait(first);
                first = false;
            }
        }
    }

    void open() {
        while (closed_) {
            auto *gate = closed_;
            closed_ = gate->next;
            __atomic_store_n(&gate->closed, 0, __ATOMIC_RELEASE);
        }
        if (all_)
            __atomic_store_n(&all_, 0, __ATOMIC_RELEASE);
    }
};
} // namespace kernel
