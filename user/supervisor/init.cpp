#include "children.hpp"
#include "controls.hpp"
#include "foreground.hpp"
#include "policy.hpp"
#include "services/service_loop.hpp"

namespace {
using namespace supervision;

class Supervisor {
    const boot::Archive &archive_;
    Policy policy_;
    ServiceLoop<> loop_;
    Lifecycle &services_;
    Children children_;
    Foreground foreground_;
    Controls &controls_;

    Result<u64> start(u32 image, const char *args, u32 unit = Child::application) {
        const auto *definition = unit == Child::application ? nullptr : &services_.unit(unit);
        return children_.launch(image, unit,
                                [&] { return policy_.start(archive_, image, args, definition); });
    }

    void forked(const Event &event) {
        const auto status = children_.forked(event.source, u32(event.message.args[0]));
        if (status == Status::no_memory || status == Status::limit || services_.shutting_down())
            Policy::stop(event.source, true);
    }

    void exited(const Event &event) {
        const auto child = children_.remove(event.source);
        if (!child.pid)
            return;
        if (child.ordinary()) {
            if (const auto waiter = foreground_.exited(child.pid))
                loop_.respond(waiter, event.status, event.message);
            return;
        }
        if (child.unit == services_.catalog.shell()) {
            controls_.clear([](abi::ReplyToken) {});
            if (const auto pid = foreground_.detach(child.pid))
                Policy::stop(pid, true);
        }
        const bool fault = event.status == Status::fault;
        services_.exited(child.unit, child.pid, fault,
                         fault ? event.message.op : i32(event.message.args[0]), clock_ms());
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
                const auto status = policy_.publish(services_.unit(i), pid, false);
                Policy::stop(pid, status != Status::ok);
                break;
            }
            case Action::kill:
                Policy::stop(services_.instance(i).pid, true);
                break;
            case Action::power:
                if (children_.empty())
                    Policy::power_off();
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
        services_.ready(
            child->unit, child->pid, clock_ms(),
            [&](Status rc) { return reply(event.token(), rc); },
            [&] { return policy_.publish(services_.unit(child->unit), child->pid, true); });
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
        if (*index == services_.catalog.shell() && op == ManagerOp::unit_restart) {
            // The current shell is running. Acknowledge its request before
            // the next drive can deliver a stop notification to the caller.
            if (reply(event.token()) == Status::ok)
                services_.command(*index, Command::restart, now);
            return;
        }
        const auto status = controls_.submit(*index, event, now);
        if (status != Status::ok)
            loop_.respond(event.token(), status);
    }

    Message task(u64 cursor) const {
        Message response{};
        const char *name = "init";
        if (!cursor) {
            response.args[0] = 1;
            response.args[1] = environment().pid;
        } else {
            --cursor;
            const auto *child = children_.next(cursor);
            if (!child)
                return {};
            response.args[0] = cursor + 1;
            response.args[1] = child->pid;
            response.args[2] = child->ordinary() ? 0 : services_.instance(child->unit).restarts;
            response.args[3] = child->ordinary();
            name = archive_.entry(child->image).name;
            if (!name)
                return {};
        }
        copy_string(response.text, sizeof(response.text), name);
        response.length = length(name);
        return response;
    }

    void run_application(Event &event) {
        const auto &args = event.message.args;
        auto launch = [&]() -> Result<u64> {
            char *cursor = event.message.text;
            const auto image = Policy::application(archive_, word(cursor));
            if (!image)
                return std::unexpected(image.error());
            return start(*image, cursor);
        };
        if (!args[0]) {
            const auto rc = foreground_.run(event.source, JobId{args[1]}, event.token(), launch);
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
        m.text[max_text - 1] = 0;
        if (ManagerOp(m.op) == ManagerOp::ready) {
            ready(event);
            return;
        }
        if (!can_control(services_, event.source, event.badge)) {
            loop_.respond(event.token(), Status::denied);
            return;
        }
        switch (ManagerOp(m.op)) {
        case ManagerOp::run:
            run_application(event);
            return;
        case ManagerOp::interrupt:
            loop_.respond(event.token(),
                          foreground_.interrupt(event.source, JobId{m.args[1]},
                                                [](u64 pid) { return Policy::stop(pid, true); }));
            return;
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
        case ManagerOp::wait_ready:
            control_unit(event);
            return;
        case ManagerOp::shutdown: {
            if (reply(event.token()) != Status::ok)
                return;
            services_.shutdown();
            controls_.clear(
                [&](abi::ReplyToken token) { loop_.respond(token, Status::cancelled); });
            u64 cursor = 0;
            while (const auto *child = children_.next(cursor))
                if (child->ordinary())
                    Policy::stop(child->pid, true);
            return;
        }
        default:
            loop_.respond(event.token(), Status::unsupported);
        }
    }

  public:
    Supervisor(const boot::Archive &archive, Lifecycle &services, Controls &controls)
        : archive_(archive), services_(services), children_(services.catalog.application_limit()),
          controls_(controls) {}

    int run() {
        if (!policy_.initialize())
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
            if (event.kind == Kind::exited)
                exited(event);
            else if (event.kind == Kind::forked)
                forked(event);
            else if (event.kind == Kind::request)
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
    auto services = supervision::Lifecycle::create(*catalog);
    if (!services)
        return 1;
    auto controls = supervision::Controls::create(*services);
    if (!controls)
        return 1;
    return Supervisor(archive, *services, *controls).run();
}
