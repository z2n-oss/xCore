#pragma once
#include "protocol/manager.hpp"
#include <xc/memory.hpp>
#include <xc/result.hpp>
#include <utility>

namespace supervision {
using namespace xc;

using services::JobId;

// An interrupt names one foreground invocation. The original run token
// stays bound to the exact PID until exit or abandonment by its shell.
class Foreground {
    struct Job {
        JobId id{};
        abi::ReplyToken waiter{};
        u64 pid{};
        bool interrupted{};
    } job_;

    u64 owner_{};
    u64 highest_{};

  public:
    Foreground() = default;
    Foreground(const Foreground &) = delete;
    Foreground &operator=(const Foreground &) = delete;

    template <class Start>
    [[nodiscard]] Status run(u64 shell, JobId id, abi::ReplyToken token, Start start) {
        if (!shell || !id.value || !token)
            return Status::invalid;
        if (owner_ && owner_ != shell)
            return Status::denied;
        if (id.value <= highest_)
            return Status::conflict;
        // Consume the number even on launch failure. No retry can make an
        // earlier interrupt select a future invocation.
        owner_ = shell;
        highest_ = id.value;
        if (job_.pid)
            return Status::busy;
        auto pid = start();
        if (!pid)
            return pid.error();
        job_ = {id, token, *pid};
        return Status::ok;
    }

    template <class Stop> [[nodiscard]] Status interrupt(u64 shell, JobId id, Stop stop) {
        if (!shell || (owner_ && shell != owner_))
            return Status::denied;
        if (!job_.pid || job_.id.value != id.value || job_.interrupted)
            return Status::missing;
        const auto rc = stop(job_.pid);
        job_.interrupted = rc == Status::ok || rc == Status::missing;
        return rc;
    }

    [[nodiscard]] abi::ReplyToken exited(u64 pid) {
        if (!pid || pid != job_.pid)
            return {};
        return std::exchange(job_, {}).waiter;
    }

    [[nodiscard]] u64 detach(u64 shell) {
        if (shell != owner_)
            return 0;
        owner_ = 0;
        highest_ = 0;
        return std::exchange(job_, {}).pid;
    }
};
} // namespace supervision
