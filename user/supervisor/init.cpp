#include "services/service_loop.hpp"
#include "lifecycle.hpp"
#include "policy.hpp"

namespace {
using namespace supervision;

constexpr u32 application = units::capacity;

struct Child {
    u32 pid{}, image{}, unit{};
    u64 waiter{};
};

struct Pending {
    u64 token{}, deadline{};
    u32 previous{};
};

class Supervisor {
    const boot::Archive &archive_;
    Policy policy_;
    ServiceLoop<> loop_;
    Lifecycle services_;
    Child children_[32]{};
    Pending control_waiters_[capacity]{};
    u32 images_[capacity]{};
    u32 shell_{};

    Child *child(u32 pid) {
        for (auto &slot : children_)
            if (slot.pid == pid)
                return &slot;
        return nullptr;
    }

    i64 start(u32 image, const char *args, u32 unit = application, u64 waiter = 0) {
        auto *slot = child(0);
        if (!slot)
            return i32(Status::limit);
        auto pid =
            policy_.start(image, args, unit == application ? nullptr : &services_.unit(unit));
        if (pid > 0)
            *slot = {u32(pid), image, unit, waiter};
        return pid;
    }

    void exited(const Event &event) {
        auto *slot = child(event.source);
        if (!slot)
            return;
        const auto old = *slot;
        *slot = {};
        if (old.waiter)
            loop_.respond(old.waiter, event.status, event.message);
        if (old.unit == application)
            return;
        if (old.unit == shell_) {
            for (auto &pending : control_waiters_)
                pending = {};
        }
        const bool fault = event.status == Status::fault;
        services_.exited(old.unit, old.pid, fault,
                         fault ? event.message.op : i32(event.message.args[0]), clock_ms());
    }

    void drive() {
        for (;;) {
            const auto work = services_.next(clock_ms());
            const auto i = work.index;
            switch (work.action) {
            case Action::idle:
                return;
            case Action::launch: {
                const auto pid = start(images_[i], services_.unit(i).args, i);
                services_.launched(i, pid, clock_ms());
                break;
            }
            case Action::notify:
                policy_.publish(services_.unit(i), services_.instance(i).pid, false);
                Policy::stop(services_.instance(i).pid, false);
                break;
            case Action::kill:
                Policy::stop(services_.instance(i).pid, true);
                break;
            case Action::power:
                for (const auto &slot : children_)
                    if (slot.pid)
                        return;
                Policy::power_off();
                return;
            }
        }
    }

    void describe_unit(u64 token, u32 i) {
        if (i >= services_.count()) {
            loop_.respond(token);
            return;
        }
        const auto &unit = services_.unit(i);
        const auto &s = services_.instance(i);
        Message out{};
        Text<max_text> row;
        row.append(unit.name)
            .append("  ")
            .append(label(unit.type))
            .append("  ")
            .append(label(s.state))
            .append("  last=")
            .append(label(s.last));
        if (s.last == Cause::fault)
            row.append(" vector=").decimal(s.code);
        else if (s.last == Cause::launch)
            row.append(" (").append(describe(Status(s.code))).append(')');
        else if (s.code)
            row.append(" code=").decimal(u32(s.code));
        if (s.state == State::waiting) {
            for (auto bits = unit.after; bits; bits &= bits - 1) {
                const auto j = __builtin_ctz(bits);
                if (!services_.satisfied(j)) {
                    row.append(" waiting_for=").append(services_.unit(j).name);
                    break;
                }
            }
        }
        if (s.deadline != forever) {
            const auto now = clock_ms();
            row.append(" next_ms=").decimal(s.deadline > now ? s.deadline - now : 0);
        }
        copy_string(out.text, sizeof(out.text), row.c_str());
        out.length = row.size();
        out.op = i + 1;
        out.args[0] = s.pid;
        out.args[1] = s.runs;
        out.args[2] = (u64(s.failures) << 32) | s.restarts;
        out.args[3] = s.kills;
        loop_.respond(token, Status::ok, out);
    }

    u64 finish_controls(u64 now) {
        auto delay = services_.delay(now);
        for (u32 i = 0; i < services_.count(); ++i) {
            auto &pending = control_waiters_[i];
            if (!pending.token)
                continue;
            const auto &s = services_.instance(i);
            bool waiting = s.state == State::stopping || s.state == State::backoff ||
                           s.state == State::starting ||
                           (s.state == State::running &&
                            (s.pid == pending.previous || services_.unit(i).type != Type::daemon));
            if (waiting && pending.deadline > now) {
                delay = min(delay, pending.deadline - now);
                continue;
            }
            if (waiting)
                loop_.respond(pending.token, Status::timeout);
            else if (pending.previous && s.state != State::running)
                loop_.respond(pending.token, Status::peer_closed);
            else
                describe_unit(pending.token, i);
            pending = {};
        }
        return delay;
    }

    void control_unit(const Event &event) {
        const auto &m = event.message;
        const auto op = ManagerOp(m.op);
        if (op == ManagerOp::unit_status && !m.text[0]) {
            describe_unit(event.token(), u32(m.args[0]));
            return;
        }
        const auto index = services_.find(m.text);
        if (index < 0) {
            loop_.respond(event.token(), Status::missing);
            return;
        }
        const auto i = u32(index);
        if (op == ManagerOp::unit_status) {
            describe_unit(event.token(), i);
            return;
        }
        auto &pending = control_waiters_[i];
        if (pending.token) {
            loop_.respond(event.token(), Status::busy);
            return;
        }
        if (op != ManagerOp::wait_replacement) {
            const auto cmd = op == ManagerOp::unit_start  ? Command::start
                             : op == ManagerOp::unit_stop ? Command::stop
                                                          : Command::restart;
            const auto status = services_.command(i, cmd, clock_ms());
            if (status != Status::ok) {
                loop_.respond(event.token(), status);
                return;
            }
            if (i == shell_ && cmd == Command::restart) {
                // The next drive() can notify this same caller to stop.
                // Commit its response before delivering the notification.
                (void)reply(event.token());
                return;
            }
        }
        pending = {event.token(), clock_ms() + 15000,
                   op == ManagerOp::wait_replacement ? u32(m.args[0]) : 0};
    }

    void list_tasks(u64 token, u64 cursor) {
        Message response{};
        for (u64 i = cursor; i <= sizeof(children_) / sizeof(Child); ++i) {
            const auto *slot = i == 0 ? nullptr : &children_[i - 1];
            if (slot && !slot->pid)
                continue;
            response.args[0] = i + 1;
            response.args[1] = slot ? slot->pid : environment().pid;
            response.args[2] =
                slot && slot->unit != application ? services_.instance(slot->unit).restarts : 0;
            response.args[3] = slot && slot->unit == application;
            const auto *name = slot ? archive_.entries[slot->image].name : "init";
            copy_string(response.text, sizeof(response.text), name);
            response.length = length(name);
            break;
        }
        loop_.respond(token, Status::ok, response);
    }

    void handle(Event &event) {
        UniqueHandle attachment(event.memory);
        auto &m = event.message;
        m.text[max_text - 1] = 0;
        if (ManagerOp(m.op) == ManagerOp::ready &&
            (event.badge == u32(Badge::lifecycle) || event.badge == u32(Badge::control))) {
            const auto *slot = child(event.source);
            auto status = !slot || slot->unit == application
                              ? Status::denied
                              : services_.ready(slot->unit, event.source, clock_ms());
            // Complete the ready request before exposing the endpoint. An
            // incoming client must not get ahead of this reply in the ring.
            if (reply(event.token(), status) == Status::ok && status == Status::ok)
                policy_.publish(services_.unit(slot->unit), event.source, true);
            return;
        }
        if (event.badge != u32(Badge::control) || event.source != services_.instance(shell_).pid ||
            services_.shutting_down()) {
            loop_.respond(event.token(), Status::denied);
            return;
        }
        switch (ManagerOp(m.op)) {
        case ManagerOp::run: {
            char *cursor = m.text;
            const auto index = archive_.find(word(cursor));
            if (index < 0 || reserved(archive_.entries[index].name)) {
                loop_.respond(event.token(), index < 0 ? Status::missing : Status::denied);
                return;
            }
            const bool background = m.args[0];
            auto pid = start(index, cursor, application, background ? 0 : event.token());
            if (pid < 0)
                loop_.respond(event.token(), Status(pid));
            else if (background) {
                Message response{};
                response.args[0] = pid;
                loop_.respond(event.token(), Status::ok, response);
            }
            return;
        }
        case ManagerOp::list_tasks:
            list_tasks(event.token(), m.args[0]);
            return;
        case ManagerOp::kill: {
            auto *slot = child(u32(m.args[0]));
            const auto status = !slot || !slot->pid         ? Status::missing
                                : slot->unit == application ? Policy::stop(slot->pid, true)
                                                            : Status::denied;
            loop_.respond(event.token(), status);
            return;
        }
        case ManagerOp::unit_status:
        case ManagerOp::unit_start:
        case ManagerOp::unit_stop:
        case ManagerOp::unit_restart:
        case ManagerOp::wait_replacement:
            control_unit(event);
            return;
        case ManagerOp::shutdown:
            // Acknowledge the shell before service shutdown starts.
            if (reply(event.token()) != Status::ok)
                return;
            services_.shutdown();
            for (const auto &slot : children_)
                if (slot.pid && slot.unit == application)
                    Policy::stop(slot.pid, true);
            return;
        default:
            loop_.respond(event.token(), Status::unsupported);
        }
    }

  public:
    explicit Supervisor(const boot::Archive &archive) : archive_(archive) {}

    int run() {
        const auto index = archive_.find(units::filename);
        if (index < 0 || !services_.load(archive_.file(index), archive_) || !policy_.initialize())
            return 1;
        shell_ = services_.find("shell");
        for (u32 i = 0; i < services_.count(); ++i)
            images_[i] = archive_.find(services_.unit(i).image);
        for (;;) {
            drive();
            auto delay = finish_controls(clock_ms());
            Event event;
            const auto status = loop_.wait(event, delay);
            if (status == Status::timeout)
                continue;
            if (status != Status::ok)
                return 2;
            if (event.kind == Kind::exited)
                exited(event);
            else if (event.kind == Kind::forked) {
                if (auto *slot = child(0))
                    *slot = {event.source, u32(event.message.args[0]), application, 0};
                if (services_.shutting_down())
                    Policy::stop(event.source, true);
            } else if (event.kind == Kind::request)
                handle(event);
        }
    }
};
} // namespace

int app_main(const xc::abi::Startup &info) {
    Supervisor supervisor(*reinterpret_cast<const xc::boot::Archive *>(info.archive));
    return supervisor.run();
}
