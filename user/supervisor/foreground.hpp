#pragma once
#include "history.hpp"
#include "protocol/manager.hpp"
#include <xc/memory.hpp>
#include <xc/result.hpp>
#include <utility>

namespace supervision {
using namespace xc;
using services::JobId;

struct JobOwner {
    u64 shell;
    Subject subject;

    constexpr bool operator==(const JobOwner &) const = default;
};

struct Job {
    JobOwner owner{};
    u64 highest{}, pid{};
    JobId id{};
    bool starting{}, interrupted{};
    Status status{};
    u32 vector{};
    u64 args[4]{};
};

// Only the current manager can exercise a token. A replacement restores
// the job (or its terminal result), then attaches a new ticket.
class Foreground {
    Job job_;
    abi::ReplyToken waiter_{};
    Journal<Job> *journal_{};

    void save() {
        if (journal_) {
            journal_->stage(0, job_);
            journal_->commit();
        }
    }

  public:
    explicit Foreground(Journal<Job> *journal = nullptr) : journal_(journal) {
        if (journal && journal->populated())
            job_ = journal->restore(0);
    }

    Foreground(const Foreground &) = delete;
    Foreground &operator=(const Foreground &) = delete;

    [[nodiscard]] Status run(JobOwner owner, JobId id, abi::ReplyToken token, auto start) {
        if (!owner.shell || !id.value || !token)
            return Status::invalid;
        if (job_.owner.shell &&
            (job_.owner.shell != owner.shell || (job_.pid && job_.owner != owner)))
            return Status::denied;
        if (id.value <= job_.highest)
            return Status::conflict;
        if (job_.pid) {
            if (job_.owner.shell) {
                job_.highest = id.value;
                save();
            }
            return Status::busy;
        }
        job_ = {.owner = owner, .highest = id.value, .id = id, .starting = true};
        save();
        const auto pid = start();
        job_.starting = false;
        if (!pid) {
            job_.status = pid.error();
            save();
            return pid.error();
        }
        job_.pid = *pid;
        waiter_ = token;
        save();
        return Status::ok;
    }

    void adopt(u64 pid) {
        if (job_.starting) {
            job_.starting = false;
            job_.pid = pid;
            if (!pid)
                job_.status = Status::cancelled;
            save();
        }
    }

    void reconcile(auto stop) {
        adopt(0);
        if (job_.interrupted && job_.pid)
            stop(job_.pid);
    }

    void attach(JobOwner owner, JobId id, abi::ReplyToken token, auto complete) {
        if (!owner.shell || owner != job_.owner || !id.value || id.value != job_.id.value)
            return complete(token, Status::cancelled, {});
        if (job_.pid) {
            // An interrupted client scope can leave its old, revoked
            // token here. Only the same shell and job may replace it.
            if (auto previous = std::exchange(waiter_, token))
                complete(previous, Status::cancelled, {});
            return;
        }
        abi::Message result{};
        result.op = job_.vector;
        memcpy(result.args, job_.args, sizeof(result.args));
        complete(token, job_.status, result);
    }

    [[nodiscard]] Status interrupt(JobOwner owner, JobId id, auto stop) {
        if (!owner.shell || (job_.owner.shell && owner != job_.owner))
            return Status::denied;
        if (!job_.pid || job_.id.value != id.value || job_.interrupted)
            return Status::missing;
        job_.interrupted = true;
        save();
        const auto rc = stop(job_.pid);
        if (rc != Status::ok && rc != Status::missing) {
            job_.interrupted = false;
            save();
        }
        return rc;
    }

    [[nodiscard]] abi::ReplyToken exited(u64 pid, Status status = Status::ok,
                                         const abi::Message &result = {}) {
        if (!pid || pid != job_.pid)
            return {};
        job_.pid = 0;
        job_.status = status;
        job_.vector = result.op;
        memcpy(job_.args, result.args, sizeof(job_.args));
        save();
        return std::exchange(waiter_, {});
    }

    void detach(u64 shell, auto stop) {
        if (shell != job_.owner.shell)
            return;
        // Stop can return before the final CPU releases the child. Keep
        // the sole foreground slot occupied until the PID's exit receipt.
        // A census can then identify at most one launch awaiting adoption.
        waiter_ = {};
        job_ = {.pid = job_.pid, .interrupted = job_.pid != 0};
        save();
        if (job_.pid)
            stop(job_.pid);
    }
};
} // namespace supervision
