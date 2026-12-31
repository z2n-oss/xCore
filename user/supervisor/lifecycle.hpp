#pragma once
#include "catalog.hpp"

namespace supervision {
using namespace xc;
using namespace xc::units;

enum class State : u8 {
    inactive,
    waiting,
    starting,
    running,
    stopping,
    backoff,
    complete,
    scheduled,
    failed
};
enum class Cause : u8 {
    none,
    success,
    exit,
    fault,
    launch,
    start_timeout,
    run_timeout,
    stopped,
    stop_timeout
};
enum class Command : u8 { start, stop, restart };
enum class Action : u8 { idle, launch, notify, kill, power };

struct Work {
    Action action{};
    u32 index{};
};

constexpr const char *label(State state) {
    constexpr const char *names[] = {"inactive", "waiting",  "starting",  "running", "stopping",
                                     "backoff",  "complete", "scheduled", "failed"};
    return names[u32(state)];
}

constexpr const char *label(Cause cause) {
    constexpr const char *names[] = {"none",        "success", "exit",
                                     "fault",       "launch",  "start-timeout",
                                     "run-timeout", "stopped", "stop-timeout"};
    return names[u32(cause)];
}

constexpr const char *label(Type type) {
    constexpr const char *names[] = {"service", "oneshot", "periodic"};
    return names[u32(type)];
}

struct Instance {
    State state{};
    Cause last{}, stopping{};
    bool notify{}, restart{}, forced{};
    i32 code{};
    u64 pid{};
    u32 runs{}, restarts{}, failures{}, kills{};
    u64 deadline{forever};
    u64 recent[max_burst]{};
    u32 retries{};

    void transition(State target, u64 when = forever) {
        state = target;
        deadline = when;
    }
};

// A single event loop owns the state machine. The host tests use a simulated
// clock and the guest uses the monotonic kernel clock. Only the adapter can
// start a process, send a notification or issue a forced stop.
class Lifecycle {
    Instance instances_[capacity]{};
    bool shutdown_{};

    void activate(u32 index) {
        auto &s = instances_[index];
        s.retries = 0;
        s.transition(State::waiting);
        for (auto bits = unit(index).after; bits; bits &= bits - 1) {
            const auto other = __builtin_ctz(bits);
            if (instances_[other].state == State::inactive)
                activate(other);
        }
    }

    void stop(u32 i, Cause cause, bool restart, u64 now) {
        auto &s = instances_[i];
        if (s.pid) {
            s.notify = true;
            s.forced = false;
            s.restart = restart;
            s.stopping = cause;
            s.transition(State::stopping, now + unit(i).stop_ms);
        } else if (restart)
            activate(i);
        else
            s.transition(State::inactive);
    }

    void finish(u32 i, Cause cause, i32 code, u64 now) {
        auto &s = instances_[i];
        const auto &spec = unit(i);
        s.pid = 0;
        s.last = cause;
        s.code = code;
        const bool failed = cause != Cause::success;
        if (failed)
            ++s.failures;
        if (shutdown_) {
            s.transition(State::inactive);
            return;
        }
        if (!failed && spec.type != Type::daemon) {
            if (spec.type == Type::periodic)
                s.transition(State::scheduled, now + spec.period_ms);
            else
                s.transition(State::complete);
            return;
        }
        if (spec.restart == Restart::never || (!failed && spec.restart != Restart::always)) {
            s.transition(failed ? State::failed : State::inactive);
            return;
        }
        // Rate limit retries over a sliding window. Reaching ready does not
        // reset the budget, so a ready/crash loop also reaches the limit.
        u32 count = 0;
        for (u32 j = 0; j < s.retries; ++j)
            if (now - s.recent[j] < spec.window_ms)
                s.recent[count++] = s.recent[j];
        s.retries = count;
        if (count >= spec.burst) {
            // The operator needs both ends of the console to issue a
            // manual recovery command. Rate-limit them through a full
            // cooldown instead of leaving the only console unreachable.
            const auto role = profile(spec.name);
            if (console_role(role))
                s.transition(State::backoff, now + spec.window_ms);
            else
                s.transition(State::failed);
            return;
        }
        s.recent[s.retries++] = now;
        s.transition(State::backoff, now + (u64(spec.backoff_ms) << count));
    }

  public:
    const Catalog &catalog;

    explicit Lifecycle(const Catalog &config) : catalog(config) {
        for (u32 i = 0; i < catalog.count(); ++i)
            if (unit(i).autostart)
                activate(i);
    }

    Lifecycle(const Lifecycle &) = delete;
    Lifecycle &operator=(const Lifecycle &) = delete;
    Lifecycle(Catalog &&) = delete;

    const Unit &unit(u32 i) const { return catalog.unit(i); }

    const Instance &instance(u32 i) const { return instances_[i]; }

    bool shutting_down() const { return shutdown_; }

    void shutdown() { shutdown_ = true; }

    bool satisfied(u32 i) const {
        return instances_[i].state ==
               (unit(i).type == Type::daemon ? State::running : State::complete);
    }

    bool blocked(u32 i) const {
        for (auto bits = unit(i).after; bits; bits &= bits - 1)
            if (!satisfied(__builtin_ctz(bits)))
                return true;
        return false;
    }

    Status command(u32 i, Command cmd, u64 now) {
        auto &s = instances_[i];
        if (shutdown_ || s.state == State::stopping)
            return Status::conflict;
        if (cmd == Command::stop && console_role(profile(unit(i).name)))
            return Status::denied;
        if (cmd == Command::start) {
            if (!s.pid)
                activate(i);
        } else
            stop(i, Cause::stopped, cmd == Command::restart, now);
        return Status::ok;
    }

    // Run until idle after each event. Progress which depends on a process
    // exit always waits for that exact PID's notification.
    Work next(u64 now) {
        for (u32 slot = 0; slot < catalog.count(); ++slot) {
            const u32 i = catalog.ordered(slot, shutdown_);
            auto &s = instances_[i];
            if (shutdown_ && s.state != State::stopping) {
                if (!s.pid) {
                    s.transition(State::inactive);
                    continue;
                }
                stop(i, Cause::stopped, false, now);
            }
            if (s.deadline <= now) {
                if (s.state == State::starting || s.state == State::running)
                    stop(i,
                         unit(i).type == Type::daemon ? Cause::start_timeout : Cause::run_timeout,
                         false, now);
                else if (s.state == State::scheduled || s.state == State::backoff)
                    s.transition(State::waiting);
            }
            if (s.state == State::stopping) {
                if (s.notify) {
                    s.notify = false;
                    return {Action::notify, i};
                }
                if (s.deadline <= now) {
                    s.forced = true;
                    ++s.kills;
                    s.deadline = forever;
                    return {Action::kill, i};
                }
                if (shutdown_)
                    return {};
            }
            if (s.state == State::waiting && !blocked(i)) {
                s.transition(State::starting, now + unit(i).timeout_ms);
                return {Action::launch, i};
            }
        }
        return {shutdown_ ? Action::power : Action::idle, 0};
    }

    u64 delay(u64 now) const {
        u64 deadline = forever;
        for (u32 slot = 0; slot < catalog.count(); ++slot) {
            const auto &s = instances_[catalog.ordered(slot, shutdown_)];
            deadline = min(deadline, s.deadline);
            if (shutdown_ && s.pid)
                break;
        }
        return deadline == forever ? forever : (deadline > now ? deadline - now : 0);
    }

    void launched(u32 i, Result<u64> pid, u64 now) {
        auto &s = instances_[i];
        if (!pid) {
            finish(i, Cause::launch, i32(pid.error()), now);
            return;
        }
        if (s.runs && (unit(i).type == Type::daemon || s.last != Cause::success))
            ++s.restarts;
        ++s.runs;
        s.pid = *pid;
        if (unit(i).type != Type::daemon)
            s.state = State::running;
    }

    // No event dispatch between validation and commit. Clients can enter a
    // newly published endpoint immediately, so the ready reply must go first.
    // A failed acknowledgement or publication preserves the startup deadline.
    template <class Ack, class Publish>
    Status ready(u32 i, u64 pid, u64 now, Ack acknowledge, Publish publish) {
        auto &s = instances_[i];
        const bool valid = pid && s.pid == pid && s.state == State::starting &&
                           unit(i).type == Type::daemon && now < s.deadline && !shutdown_;
        if (const auto rc = acknowledge(valid ? Status::ok : Status::conflict); rc != Status::ok)
            return rc;
        if (!valid)
            return Status::conflict;
        if (const auto rc = publish(); rc != Status::ok)
            return rc;
        s.transition(State::running);
        return Status::ok;
    }

    void exited(u32 i, u64 pid, bool fault, i32 code, u64 now) {
        auto &s = instances_[i];
        if (!pid || s.pid != pid)
            return;
        auto cause = fault                                ? Cause::fault
                     : code || s.state == State::starting ? Cause::exit
                                                          : Cause::success;
        if (s.state == State::stopping) {
            cause = s.stopping;
            if (cause == Cause::stopped) {
                s.pid = 0;
                s.code = code;
                s.last = s.forced ? Cause::stop_timeout : fault ? Cause::fault : Cause::stopped;
                if (s.restart && !shutdown_)
                    activate(i);
                else
                    s.transition(State::inactive);
                return;
            }
        }
        finish(i, cause, code, now);
    }
};
} // namespace supervision
