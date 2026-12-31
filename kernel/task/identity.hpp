#pragma once
#include <xc/base.hpp>

namespace kernel {
struct Process;

// The low word names a directory entry. The high word survives reuse.
// Zero and the signed error range never identify a live task.
struct TaskId {
    xc::u64 value;

    constexpr xc::u32 index() const { return xc::u32(value) - 1; }

    constexpr bool reusable() const { return (value >> 32) < 0x7fffffff; }

    constexpr xc::u64 next(xc::u32 slot) const {
        return reusable() ? ((value >> 32) + 1) << 32 | (xc::u64(slot) + 1) : 0;
    }
};

// The process directory retains this gate after the object is gone.
// Closing a gate grants exclusive access to its current binding.
struct ProcessGate {
    TaskId name{};
    Process *object{};
    ProcessGate *next{};
    xc::u32 closed{};
};

// A lookup selects the gate to protect without borrowing a payload.
// Recheck the binding under that protection, followed by the TID,
// request token or handle that authorized the lookup.
class PublishedProcess {
    ProcessGate *owner_{};

  public:
    PublishedProcess() = default;
    PublishedProcess(const PublishedProcess &) = delete;
    PublishedProcess &operator=(const PublishedProcess &) = delete;

    ProcessGate *get() const { return __atomic_load_n(&owner_, __ATOMIC_ACQUIRE); }

    void set(ProcessGate *owner) { __atomic_store_n(&owner_, owner, __ATOMIC_RELEASE); }
};

struct Thread;

// Read the owner first. A participant that covered that gate and
// rechecked it can follow object until it leaves admission.
struct ThreadCell {
    TaskId name{};
    PublishedProcess owner;
    Thread *object{};
};

ThreadCell *thread_cell(xc::u32 slot);
} // namespace kernel
