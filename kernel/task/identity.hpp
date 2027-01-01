#pragma once
#include "sync.hpp"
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

// A running assignment pins these counters. CPUs sharing a lane may
// enter together. Distinct lanes do not compete for a cache line.
struct LocalReaders {
    struct Lane {
        u32 count{};
        u8 padding[64 - sizeof(count)];

        void leave() { __atomic_fetch_sub(&count, 1, __ATOMIC_RELEASE); }
    };

    static void release(Lane *lane) { lane->leave(); }

    using Pin = UniqueResource<Lane *, release>;
    static constexpr unsigned width = 512 / sizeof(Lane);
    Lane lanes[width]{};

    Lane &operator[](unsigned cpu) { return lanes[cpu % width]; }

    bool empty() const {
        for (const auto &lane : lanes)
            if (__atomic_load_n(&lane.count, __ATOMIC_SEQ_CST))
                return false;
        return true;
    }
};

// The process directory retains this gate after the object is gone.
// Closing a gate grants exclusive access to its current binding.
struct alignas(64) ProcessGate {
    TaskId name{};
    Process *object{};
    TicketLock access{contention::Group::process};
    LocalReaders *local{};
    ClaimLock route{contention::Group::route};

    // Refuse late arrivals before publishing anything. Otherwise a stream
    // of failed claims can keep a draining writer busy forever. The second
    // check closes the race with a writer taking its ticket in between.
    [[nodiscard]] bool try_route() {
        if (access.busy() || !route.try_lock())
            return false;
        if (!access.busy())
            return true;
        route.unlock();
        return false;
    }

    bool drained() const { return !route.busy() && (!local || local->empty()); }

    // Sequential consistency orders the writer's ticket against this
    // publication. Either the reader sees the ticket or the owner sees
    // the reader. Only an existing assignment may use this entry.
    [[nodiscard]] LocalReaders::Pin enter(LocalReaders::Lane &lane) {
        if (access.busy())
            return {};
        __atomic_fetch_add(&lane.count, 1, __ATOMIC_SEQ_CST);
        if (!access.busy())
            return LocalReaders::Pin{&lane};
        lane.leave();
        return {};
    }

    [[nodiscard]] LocalReaders::Pin enter(unsigned cpu) { return enter((*local)[cpu]); }

    void drain(auto wait) {
        while (!drained()) {
            wait();
            arch::relax();
        }
    }

    bool try_lock() {
        if (!access.try_lock())
            return false;
        if (drained())
            return true;
        access.unlock();
        return false;
    }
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
