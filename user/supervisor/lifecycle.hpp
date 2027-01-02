#pragma once
#include "catalog.hpp"
#include "history.hpp"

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

struct UnitState {
    State state{State::inactive};
    Cause last{}, stopping{};
    bool restart{}, forced{}, publishing{};
    i32 code{};
    u32 retries{};
    u64 pid{};
    u32 runs{}, restarts{}, failures{}, kills{};
    u64 deadline{forever};
    u64 recent[max_burst]{};
};

struct Instance : UnitState {
    // Rebuilt from the graph, committed state and outstanding stop work.
    u32 missing{}, next{};
    bool notify{};
};

// A single event loop owns the state machine. The host tests use a simulated
// clock and the guest uses the monotonic kernel clock. Only the adapter can
// start a process, send a notification or issue a forced stop.
class Lifecycle {
    Storage<Instance> instances_;
    Storage<u64> due_;
    usize leaves_{1};
    u32 remaining_{};
    bool shutdown_{};

    Journal<UnitState> *journal_{};

    void stage(u32 i) {
        if (journal_)
            journal_->stage(i, instance(i));
    }

    void commit() {
        if (journal_)
            journal_->commit();
    }

    explicit Lifecycle(const Catalog &config) : catalog(config) {}

    // Index by topological rank. Each subtree stores the earliest time
    // any member can advance. Immediate work has time zero. Choose the
    // first eligible rank even when several deadlines have elapsed.
    void schedule(u32 i) {
        if (shutdown_)
            return;
        const auto &s = instance(i);
        const bool ready =
            (s.state == State::waiting && !s.missing) || (s.state == State::stopping && s.notify);
        auto *times = due_.get();
        auto node = leaves_ + unit(i).rank;
        auto next = ready ? 0 : s.deadline;
        while (next != times[node]) {
            times[node] = next;
            if (node == 1)
                break;
            next = min(next, times[node ^ 1]);
            node /= 2;
        }
    }

    u32 due(u64 now) const {
        const auto *times = due_.get();
        if (times[1] == forever || times[1] > now)
            return catalog.count();
        usize node = 1;
        while (node < leaves_) {
            node *= 2;
            if (times[node] == forever || times[node] > now)
                ++node;
        }
        return catalog.ordered(node - leaves_);
    }

    void transition(u32 i, State state, u64 deadline = forever) {
        const bool before = satisfied(i);
        auto &s = instances_.get()[i];
        s.state = state;
        s.deadline = deadline;
        stage(i);
        schedule(i);
        if (before == satisfied(i))
            return;
        for (auto j : catalog.followers(i)) {
            auto &child = instances_.get()[j];
            if (before)
                ++child.missing;
            else
                --child.missing;
            if (child.state == State::waiting)
                schedule(j);
        }
    }

    // Mark on insertion so a shared prerequisite is visited only once.
    // The transient list consumes no stack per level of the graph.
    void activate(u32 index) {
        u32 head = catalog.count();
        auto push = [&](u32 i) {
            auto &s = instances_.get()[i];
            s.retries = 0;
            if (s.missing) {
                s.next = head;
                head = i;
            }
            transition(i, State::waiting);
        };
        push(index);
        while (head != catalog.count()) {
            const auto i = head;
            head = instance(i).next;
            for (auto prior : catalog.after(i))
                if (instance(prior).state == State::inactive)
                    push(prior);
        }
    }

    void stop(u32 i, Cause cause, bool restart, u64 now) {
        auto &s = instances_.get()[i];
        if (s.pid) {
            s.notify = true;
            s.forced = false;
            s.restart = restart;
            s.stopping = cause;
            transition(i, State::stopping, now + unit(i).stop_ms);
        } else if (restart)
            activate(i);
        else
            transition(i, State::inactive);
    }

    void finish(u32 i, Cause cause, i32 code, u64 now) {
        auto &s = instances_.get()[i];
        const auto &spec = unit(i);
        s.pid = 0;
        s.last = cause;
        s.code = code;
        const bool failed = cause != Cause::success;
        if (failed)
            ++s.failures;
        if (shutdown_) {
            transition(i, State::inactive);
            return;
        }
        if (!failed && spec.type != Type::daemon) {
            if (spec.type == Type::periodic)
                transition(i, State::scheduled, now + spec.period_ms);
            else
                transition(i, State::complete);
            return;
        }
        if (spec.restart == Restart::never || (!failed && spec.restart != Restart::always)) {
            transition(i, failed ? State::failed : State::inactive);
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
                transition(i, State::backoff, now + spec.window_ms);
            else
                transition(i, State::failed);
            return;
        }
        s.recent[s.retries++] = now;
        transition(i, State::backoff, now + (u64(spec.backoff_ms) << count));
    }

  public:
    const Catalog &catalog;

    [[nodiscard]] static Result<Lifecycle> create(const Catalog &config,
                                                  Journal<UnitState> *journal = nullptr,
                                                  bool (*present)(Profile) = nullptr) {
        Lifecycle manager(config);
        const auto count = config.count();
        while (manager.leaves_ < count)
            manager.leaves_ *= 2;
        manager.instances_ = records<Instance>(count);
        manager.due_ = records<u64>(2 * manager.leaves_);
        if (!manager.instances_ || !manager.due_)
            return std::unexpected(Status::no_memory);
        for (usize i = 0; i < 2 * manager.leaves_; ++i)
            manager.due_.get()[i] = forever;
        manager.journal_ = journal;
        if (journal && journal->populated()) {
            for (u32 i = 0; i < count; ++i) {
                auto &s = manager.instances_.get()[i];
                static_cast<UnitState &>(s) = journal->restore(i);
                s.notify = s.state == State::stopping && !s.forced;
            }
            for (u32 i = 0; i < count; ++i) {
                auto &s = manager.instances_.get()[i];
                for (auto prior : config.after(i))
                    s.missing += !manager.satisfied(prior);
                manager.schedule(i);
            }
        } else {
            for (u32 i = 0; i < count; ++i)
                manager.instances_.get()[i].missing = config.after(i).size();
            for (u32 i = 0; i < count; ++i)
                if (config.unit(i).autostart && manager.instance(i).state == State::inactive &&
                    (!present || present(profile(config.unit(i).name))))
                    manager.activate(i);
            if (journal)
                for (u32 i = 0; i < count; ++i)
                    manager.stage(i);
            manager.commit();
        }
        return manager;
    }

    static Result<Lifecycle> create(Catalog &&, Journal<UnitState> * = nullptr) = delete;
    Lifecycle(Lifecycle &&) = default;
    Lifecycle(const Lifecycle &) = delete;
    Lifecycle &operator=(const Lifecycle &) = delete;

    const Unit &unit(u32 i) const { return catalog.unit(i); }

    const Instance &instance(u32 i) const { return instances_.get()[i]; }

    bool shutting_down() const { return shutdown_; }

    void shutdown() {
        if (!shutdown_)
            remaining_ = catalog.count();
        shutdown_ = true;
    }

    bool satisfied(u32 i) const {
        return instances_.get()[i].state ==
               (unit(i).type == Type::daemon ? State::running : State::complete);
    }

    bool blocked(u32 i) const { return instance(i).missing != 0; }

    Status command(u32 i, Command cmd, u64 now) {
        ScopeExit persist{[&] { commit(); }};
        auto &s = instances_.get()[i];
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

    // During shutdown the cursor advances once through the reverse
    // dependency order. Wait for each exact PID before moving on.
    Work next(u64 now) {
        ScopeExit persist{[&] { commit(); }};
        for (;;) {
            u32 i;
            if (shutdown_) {
                if (!remaining_)
                    return {Action::power, 0};
                i = catalog.ordered(remaining_ - 1);
                if (!instance(i).pid) {
                    transition(i, State::inactive);
                    --remaining_;
                    continue;
                }
                if (instance(i).state != State::stopping)
                    stop(i, Cause::stopped, false, now);
            } else {
                i = due(now);
                if (i == catalog.count())
                    return {};
            }
            auto &s = instances_.get()[i];
            if (s.state == State::starting || s.state == State::running)
                stop(i, unit(i).type == Type::daemon ? Cause::start_timeout : Cause::run_timeout,
                     false, now);
            else if (s.state == State::scheduled || s.state == State::backoff)
                transition(i, State::waiting);
            if (s.state == State::stopping) {
                if (s.notify) {
                    s.notify = false;
                    schedule(i);
                    return {Action::notify, i};
                }
                if (s.deadline == forever || now < s.deadline)
                    return {};
                s.forced = true;
                ++s.kills;
                transition(i, State::stopping);
                return {Action::kill, i};
            }
            if (!blocked(i)) {
                transition(i, State::starting, now + unit(i).timeout_ms);
                return {Action::launch, i};
            }
        }
    }

    u64 delay(u64 now) const {
        if (shutdown_ && !remaining_)
            return forever;
        const auto deadline =
            shutdown_ ? instance(catalog.ordered(remaining_ - 1)).deadline : due_.get()[1];
        return deadline == forever ? forever : (deadline > now ? deadline - now : 0);
    }

    void launched(u32 i, Result<u64> pid, u64 now) {
        ScopeExit persist{[&] { commit(); }};
        auto &s = instances_.get()[i];
        if (!pid) {
            finish(i, Cause::launch, i32(pid.error()), now);
            return;
        }
        if (s.runs && (unit(i).type == Type::daemon || s.last != Cause::success))
            ++s.restarts;
        ++s.runs;
        s.pid = *pid;
        if (unit(i).type != Type::daemon)
            transition(i, State::running, s.deadline);
        else
            stage(i);
    }

    // No event dispatch between validation and commit. Clients can enter a
    // newly published endpoint immediately, so the ready reply must go first.
    // A failed acknowledgement or publication preserves the startup deadline.
    template <class Ack, class Publish>
    Status ready(u32 i, u64 pid, u64 now, Ack acknowledge, Publish publish) {
        auto &s = instances_.get()[i];
        const bool valid = pid && s.pid == pid && s.state == State::starting &&
                           unit(i).type == Type::daemon && now < s.deadline && !shutdown_;
        if (!valid) {
            const auto rc = acknowledge(Status::conflict);
            return rc == Status::ok ? Status::conflict : rc;
        }
        // After this commit, a replacement may complete idempotent
        // publication even if the old acknowledgement was lost.
        s.publishing = true;
        stage(i);
        commit();
        auto rc = acknowledge(Status::ok);
        if (rc == Status::ok)
            rc = publish();
        s.publishing = false;
        if (rc == Status::ok)
            transition(i, State::running);
        else
            stage(i);
        commit();
        return rc;
    }

    void reconcile(u32 i, auto publish, auto kill) {
        auto &s = instances_.get()[i];
        // Census and exit replay have finished. No published PID exists
        // for an interrupted launch left in this state.
        if (s.state == State::starting && !s.pid)
            transition(i, State::waiting);
        else if (s.publishing) {
            s.publishing = false;
            if (publish(s.pid) == Status::ok)
                transition(i, State::running);
            else
                stage(i);
        } else if (s.state == State::stopping && s.forced)
            kill(s.pid);
        commit();
    }

    void exited(u32 i, u64 pid, bool fault, i32 code, u64 now) {
        ScopeExit persist{[&] { commit(); }};
        auto &s = instances_.get()[i];
        if (!pid || s.pid != pid)
            return;
        s.publishing = false;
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
                    transition(i, State::inactive);
                return;
            }
        }
        finish(i, cause, code, now);
    }
};
} // namespace supervision
