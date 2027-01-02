#include "children.hpp"
#include "command.hpp"
#include "protocol/fault.hpp"
#include "controls.hpp"
#include "recovery.hpp"
#include "policy.hpp"
#include "services/service_loop.hpp"

namespace {
using namespace supervision;

class Supervisor {
    const boot::Archive &archive_;
    Recovery &recovery_;
    ServiceLoop<> loop_;
    Lifecycle &services_;
    Children children_;
    Foreground foreground_;
    Controls &controls_;

    // Only this program interprets the launch label. A fork is always
    // an application even when its parent was a managed instance.
    enum class Origin : u32 { application, foreground, unit };

    Result<u64> start(u32 image, const char *args, u32 unit = Child::application,
                      bool foreground = false, ReplyToken on_behalf = {}, u16 mask = 0022,
                      const char *directory = "/") {
        const auto *definition = unit == Child::application ? nullptr : &services_.unit(unit);
        const auto origin = definition   ? Origin::unit
                            : foreground ? Origin::foreground
                                         : Origin::application;
        const auto label = (u64(origin) << 32) | (definition ? unit : image);
        return children_.launch(image, unit, [&] {
            return Policy::start(archive_, image, args, definition, label, on_behalf,
                                 services_.catalog.accounts(), mask, directory);
        });
    }

    u32 image_of(u64 label) const {
        return Origin(label >> 32) == Origin::unit ? services_.catalog.image(u32(label))
                                                   : u32(label);
    }

    bool adopt(const custody::Identity &identity) {
        const auto pid = identity.pid;
        const auto origin =
            identity.origin == Kind::forked ? Origin::application : Origin(identity.label >> 32);
        const auto i = origin == Origin::unit ? u32(identity.label) : Child::application;
        if (!children_.adopt({pid, image_of(identity.label), i}))
            return false;
        if (origin == Origin::foreground)
            foreground_.adopt(pid);
        else if (origin == Origin::unit) {
            const auto &s = services_.instance(i);
            if (s.state == State::starting && !s.pid)
                services_.launched(i, pid, clock_ms());
        }
        return true;
    }

    void changed(const custody::Change &change) {
        if (change.kind == Kind::forked) {
            const auto status = children_.forked(change.pid, image_of(change.label));
            if (status == Status::no_memory || status == Status::limit || services_.shutting_down())
                Policy::stop(change.pid, true);
            return;
        }
        const auto child = children_.remove(change.pid);
        if (!child.pid)
            return;
        if (child.ordinary()) {
            Message result{};
            result.op = change.vector;
            memcpy(result.args, change.args, sizeof(result.args));
            if (const auto waiter = foreground_.exited(child.pid, change.status, result))
                loop_.respond(waiter, change.status, result);
            return;
        }
        if (child.unit == services_.catalog.shell()) {
            controls_.clear([](abi::ReplyToken) {});
            foreground_.detach(child.pid, [](u64 pid) { Policy::stop(pid, true); });
        }
        const bool fault = change.status == Status::fault;
        services_.exited(child.unit, child.pid, fault, fault ? change.vector : i32(change.args[0]),
                         clock_ms());
    }

    void stop_applications() {
        u64 cursor = 0;
        while (const auto *child = children_.next(cursor))
            if (child->ordinary())
                Policy::stop(child->pid, true);
    }

    bool restore() {
        if (recovery_.shutting_down())
            services_.shutdown();
        if (!recovery_.census([&](const auto &entry) { return adopt(entry); }) ||
            !recovery_.drain([&](const auto &event) { changed(event); }))
            return false;
        auto kill = [](u64 pid) { return Policy::stop(pid, true); };
        for (u32 i = 0; i < services_.catalog.count(); ++i)
            services_.reconcile(
                i, [&](u64 pid) { return Policy::publish(services_.unit(i), pid, true); }, kill);
        foreground_.reconcile(kill);
        if (services_.shutting_down())
            stop_applications();
        return Policy::open() == Status::ok;
    }

    void drive() {
        for (;;) {
            const auto [action, i] = services_.next(clock_ms());
            switch (action) {
            case Action::idle:
                return;
            case Action::launch: {
                const auto pid = start(services_.catalog.image(i), services_.unit(i).args, i);
                services_.launched(i, pid, clock_ms());
                break;
            }
            case Action::notify: {
                const auto pid = services_.instance(i).pid;
                const auto status = Policy::publish(services_.unit(i), pid, false);
                Policy::stop(pid, status != Status::ok);
                break;
            }
            case Action::kill:
                Policy::stop(services_.instance(i).pid, true);
                break;
            case Action::power:
                if (children_.empty())
                    (void)loop_.post(Recovery::port(), message(custody::Op::power));
                return;
            }
        }
    }

    void ready(const Event &event) {
        const auto *child = children_.find(event.source);
        if (!child || child->ordinary() ||
            event.badge != u32(Policy::manager_badge(profile(services_.unit(child->unit).name)))) {
            (void)reply(event.token(), Status::denied);
            return;
        }
        if (services_.instance(child->unit).state == State::running) {
            (void)reply(event.token());
            return;
        }
        services_.ready(
            child->unit, child->pid, clock_ms(),
            [&](Status rc) { return reply(event.token(), rc); },
            [&] { return Policy::publish(services_.unit(child->unit), child->pid, true); });
    }

    void control_unit(const Event &event) {
        const auto &m = event.message;
        const auto op = ManagerOp(m.op);
        const auto now = clock_ms();
        if (op == ManagerOp::unit_status && !m.text[0]) {
            loop_.respond(event.token(), Status::ok, unit_row(services_, m.args[0], now));
            return;
        }
        const auto index = services_.catalog.find(m.text);
        if (!index) {
            loop_.respond(event.token(), index.error());
            return;
        }
        if (op == ManagerOp::unit_status) {
            loop_.respond(event.token(), Status::ok, unit_row(services_, *index, now));
            return;
        }
        if (op == ManagerOp::unit_terminate) {
            const auto pid = services_.instance(*index).pid;
            // A delayed control message must never kill a replacement.
            loop_.respond(event.token(),
                          pid && pid == m.args[0] ? Policy::stop(pid, true) : Status::missing);
            return;
        }
        if (*index == services_.catalog.shell() && op == ManagerOp::unit_restart) {
            // Commit intent first. Send the reply before the next drive
            // can deliver a stop notification to the caller.
            const auto status = services_.command(*index, Command::restart, now);
            (void)reply(event.token(), status);
            return;
        }
        const auto status = controls_.submit(*index, event, now, [&](abi::ReplyToken prior) {
            loop_.respond(prior, Status::cancelled);
        });
        if (status != Status::ok)
            loop_.respond(event.token(), status);
    }

    Message task(u64 cursor) const {
        Message response{};
        const char *name = cursor ? "manager" : "init";
        if (cursor < 2) {
            response.args[0] = cursor + 1;
            response.args[1] = cursor ? environment().pid : recovery_.root();
        } else {
            cursor -= 2;
            const auto *child = children_.next(cursor);
            if (!child)
                return {};
            response.args[0] = cursor + 2;
            response.args[1] = child->pid;
            response.args[2] = child->ordinary() ? 0 : services_.instance(child->unit).restarts;
            response.args[3] = child->ordinary();
            name = child->ordinary() ? archive_.entry(child->image).name
                                     : services_.unit(child->unit).name;
            if (!name)
                return {};
        }
        copy_string(response.text, sizeof(response.text), name);
        response.length = length(name);
        return response;
    }

    void run_application(Event &event, JobOwner owner) {
        const auto &args = event.message.args;
        auto launch = [&]() -> Result<u64> {
            char payload[RunPayload::capacity];
            const auto command = decode_command(event, payload);
            if (!command)
                return std::unexpected(command.error());
            char *cursor = command->line;
            const auto image = Policy::application(archive_, word(cursor));
            if (!image)
                return std::unexpected(image.error());
            if (args[2] > 0777)
                return std::unexpected(Status::invalid);
            return start(*image, cursor, Child::application, !args[0], event.token(), args[2],
                         command->directory);
        };
        if (!args[0]) {
            const auto rc = foreground_.run(owner, JobId{args[1]}, event.token(), launch);
            if (rc != Status::ok)
                loop_.respond(event.token(), rc);
        } else if (args[0] == 1 && !args[1]) {
            if (const auto pid = launch()) {
                Message response{};
                response.args[0] = *pid;
                loop_.respond(event.token(), Status::ok, response);
            } else
                loop_.respond(event.token(), pid.error());
        } else
            loop_.respond(event.token(), Status::invalid);
    }

    void handle(Event &event) {
        UniqueHandle attachment(event.memory);
        auto &m = event.message;
        if (ManagerOp(m.op) != ManagerOp::run)
            m.text[max_text - 1] = 0;
        if (ManagerOp(m.op) == ManagerOp::ready) {
            ready(event);
            return;
        }
        if (!can_control(services_, event.source, event.badge)) {
            loop_.respond(event.token(), Status::denied);
            return;
        }
        if (FaultOp(m.op) == FaultOp::crash)
            __builtin_trap();
        switch (const auto op = ManagerOp(m.op)) {
        case ManagerOp::run:
        case ManagerOp::attach:
        case ManagerOp::interrupt: {
            const auto subject = request_subject(event.token());
            if (!subject) {
                loop_.respond(event.token(), subject.error());
                return;
            }
            const JobOwner owner{event.source, *subject};
            const JobId job{m.args[1]};
            if (op == ManagerOp::run)
                run_application(event, owner);
            else if (op == ManagerOp::attach)
                foreground_.attach(owner, job, event.token(),
                                   [&](ReplyToken target, Status status, const Message &result) {
                                       loop_.respond(target, status, result);
                                   });
            else
                loop_.respond(event.token(), foreground_.interrupt(owner, job, [](u64 pid) {
                    return Policy::stop(pid, true);
                }));
            return;
        }
        case ManagerOp::list_tasks:
            loop_.respond(event.token(), Status::ok, task(m.args[0]));
            return;
        case ManagerOp::kill: {
            const auto *child = children_.find(m.args[0]);
            const auto status = !child              ? Status::missing
                                : child->ordinary() ? Policy::stop(child->pid, true)
                                                    : Status::denied;
            loop_.respond(event.token(), status);
            return;
        }
        case ManagerOp::unit_status:
        case ManagerOp::unit_start:
        case ManagerOp::unit_stop:
        case ManagerOp::unit_restart:
        case ManagerOp::unit_terminate:
        case ManagerOp::wait_ready:
            control_unit(event);
            return;
        case ManagerOp::shutdown: {
            recovery_.shutdown();
            services_.shutdown();
            (void)reply(event.token());
            controls_.clear(
                [&](abi::ReplyToken token) { loop_.respond(token, Status::cancelled); });
            stop_applications();
            return;
        }
        default:
            loop_.respond(event.token(), Status::unsupported);
        }
    }

  public:
    Supervisor(const boot::Archive &archive, Lifecycle &services, Controls &controls,
               Recovery &recovery, Journal<Job> &jobs)
        : archive_(archive), recovery_(recovery), services_(services),
          children_(services.catalog.application_limit()), foreground_(&jobs), controls_(controls) {
    }

    int run() {
        if (!restore())
            return 1;
        for (;;) {
            drive();
            const auto now = clock_ms();
            const auto pending = controls_.poll(now, [&](abi::ReplyToken token, Status rc, u32 i) {
                if (rc == Status::ok)
                    loop_.respond(token, rc, unit_row(services_, i, now));
                else
                    loop_.respond(token, rc);
            });
            Event event;
            const auto status = loop_.wait(event, min(pending, services_.delay(now)));
            if (status == Status::timeout)
                continue;
            if (status != Status::ok)
                return 2;
            if (event.kind == Kind::notification && (event.message.args[0] & custody::advanced)) {
                if (!recovery_.receive([&](const auto &change) { changed(change); }))
                    return 3;
            } else if (event.kind == Kind::request)
                handle(event);
        }
    }
};
} // namespace

int app_main(const xc::abi::Startup &) {
    const auto &info = xc::environment();
    const auto archive = xc::boot::Archive::view(info.view, info.view_bytes);
    const auto index = archive.find(xc::units::filename);
    if (index < 0)
        return 1;
    const auto catalog = supervision::Catalog::decode(archive.file(index), archive);
    if (!catalog)
        return 1;
    supervision::Recovery recovery;
    if (!recovery.open(catalog->count()))
        return 1;
    auto units = recovery.units();
    auto jobs = recovery.jobs();
    auto services = supervision::Lifecycle::create(*catalog, &units, supervision::Policy::present);
    if (!services)
        return 1;
    auto controls = supervision::Controls::create(*services);
    if (!controls)
        return 1;
    return Supervisor(archive, *services, *controls, recovery, jobs).run();
}
