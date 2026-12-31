#pragma once
#include "limits.hpp"

namespace kernel {
struct Process;

// Process storage is permanent. A lookup selects the owner to protect.
// Recheck the binding under that protection, followed by the TID,
// request token or handle that authorized the lookup.
class PublishedProcess {
    Process *owner_{};

  public:
    PublishedProcess() = default;
    PublishedProcess(const PublishedProcess &) = delete;
    PublishedProcess &operator=(const PublishedProcess &) = delete;

    Process *get() const { return __atomic_load_n(&owner_, __ATOMIC_ACQUIRE); }

    void set(Process *owner) { __atomic_store_n(&owner_, owner, __ATOMIC_RELEASE); }
};

// Keep the directory outside the payload overwritten by reserve_thread.
inline constinit PublishedProcess thread_owners[max_threads];
} // namespace kernel
