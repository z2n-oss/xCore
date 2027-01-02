#pragma once
#include "client/console.hpp"
#include "client/credentials.hpp"
#include "client/manager.hpp"
#include "protocol/identity.hpp"

namespace shell {
using namespace services;

class Session {
    using Op = identity::Op;
    using Proof = identity::Proof;

    identity::Sessions sessions_;
    UniqueHandle lifetime_;
    bool interrupted_{};

    Status hidden(Handle page, usize offset, const char *prompt) {
        auto call = message(TerminalOp::hidden_line);
        call.args[0] = offset;
        if (!copy_string(call.text, sizeof(call.text), prompt))
            return Status::too_large;
        call.length = length(prompt);
        const auto rc =
            request(service(Slot::terminal), call, page, Rights::read | Rights::write).status;
        if (rc == Status::peer_closed)
            interrupted_ = true;
        else
            print("\n");
        return rc;
    }

    static Result<Message> send(RequestTarget issuer, const Message &call, Handle proof = {}) {
        const auto response = request(issuer, call, proof, Rights::read);
        if (response.status != Status::ok)
            return std::unexpected(response.status);
        return response.message;
    }

    // No password bytes enter the command buffer or the IPC rings.
    Result<Message> exchange(const Message &call) {
        const auto op = Op(call.op);
        const auto consent = op == Op::enroll || op == Op::login || op == Op::logout
                                 ? abi::Consent::issue
                                 : abi::Consent::none;
        const RequestTarget issuer{service(Slot::identity), consent};
        const bool current = op == Op::login || op == Op::password;
        const bool replace = op == Op::enroll || op == Op::add_user || op == Op::password;
        if (!current && !replace)
            return send(issuer, call);
        auto page = create_memory(1);
        if (!page)
            return std::unexpected(page.error());
        auto view = Mapping::map(page->get(), true);
        if (!view)
            return std::unexpected(view.error());
        ScopeExit wipe{[&] { view->data<Proof>()->clear(); }};
        if (current) {
            const auto rc = hidden(page->get(), offsetof(Proof, current), "Password: ");
            if (rc != Status::ok)
                return std::unexpected(rc);
        }
        if (replace) {
            auto rc = hidden(page->get(), offsetof(Proof, replacement), "New password: ");
            if (rc == Status::ok)
                rc = hidden(page->get(), offsetof(Proof, confirmation), "Confirm password: ");
            if (rc != Status::ok)
                return std::unexpected(rc);
        }
        return send(issuer, call, page->get());
    }

    static Result<Message> state() {
        const auto issuer = service(Slot::identity);
        if (!issuer)
            return std::unexpected(Status::unavailable);
        auto state = send(issuer, message(Op::state));
        if (state || state.error() != Status::peer_closed)
            return state;
        // Readiness can race the first console command. Only the
        // non-mutating query can be retried across a service restart.
        const auto ready = manager::unit(ManagerOp::wait_ready, "identity");
        if (!ready)
            return std::unexpected(ready.error());
        return send(issuer, message(Op::state));
    }

    void show() const {
        const auto actor = sessions_.current();
        if (!actor)
            return line("no active session");
        print("{} uid={} gid={} groups={}", actor->name, actor->uid, actor->gid, actor->gid);
        for (usize i = 0; i < actor->count; ++i)
            print(",{}", actor->groups[i]);
        line(actor->administrator ? " administrator" : "");
    }

    static Result<Message> arguments(Op op, char *args) {
        auto call = message(op);
        if (op == Op::login || op == Op::enroll || op == Op::add_user || op == Op::add_group ||
            op == Op::join || op == Op::disable) {
            const auto *name = word(args);
            if (!identity::valid_name(name))
                return std::unexpected(Status::invalid);
            copy_string(call.text, identity::name_size, name);
        }
        if (op == Op::join) {
            const auto *group = word(args);
            if (!identity::valid_name(group))
                return std::unexpected(Status::invalid);
            copy_string(call.text + identity::name_size, identity::name_size, group);
        }
        if (op == Op::add_user && *args) {
            if (!equal(word(args), "admin"))
                return std::unexpected(Status::invalid);
            call.args[0] = 1;
        }
        if (*args)
            return std::unexpected(Status::invalid);
        return call;
    }

    void execute(Op op, char *args, bool detached) {
        auto call = arguments(op, args);
        if (!call)
            return report(call.error());
        if (!required())
            return report(Status::unavailable);
        if (detached && (op == Op::logout || op == Op::disable))
            return line("use fg before changing session ownership");
        const bool start = op == Op::enroll || op == Op::login;
        if (op != Op::state) {
            const auto user = sessions_.current();
            if (start && user)
                return line("log out first");
            if (!start && op != Op::logout &&
                (!user || (op != Op::password && !user->administrator)))
                return report(Status::denied);
        }
        if (op == Op::state || start || op == Op::password) {
            auto result = state();
            if (!result)
                return report(result.error());
            if (op == Op::state) {
                line(result->args[0] ? "accounts initialized" : "enrollment required");
                if (result->args[1])
                    line("authentication throttled");
                return;
            }
            if (start && !sessions_.enabled())
                return report(Status::unavailable);
            if (op == Op::enroll && result->args[0])
                return line("already enrolled, use login");
            if (op == Op::login && !result->args[0])
                return line("enrollment required");
            if (result->args[1])
                return line("authentication throttled");
        }
        if (start) {
            auto lease = create_lease(service(Slot::identity));
            if (!lease)
                return report(lease.error());
            lifetime_ = std::move(*lease);
            call->args[1] = lifetime_.get().value;
        }
        const auto response = exchange(*call);
        // An interrupted activation may have already installed our
        // subject. Keep its lease if the switch actually took effect.
        if (!sessions_.current())
            lifetime_.reset();
        if (!response) {
            if (response.error() == Status::peer_closed || response.error() == Status::timeout)
                return line("account request interrupted, check accounts and id");
            return report(response.error());
        }
        if (response->args[0]) {
            println("account saved, login required to retry activation ({})",
                    describe(Status(-i32(response->args[0]))));
        } else if (start) {
            show();
        } else
            line(op == Op::logout ? "logged out" : "account data saved");
    }

  public:
    // Retire and wipe the proof page before waiting for a replacement
    // terminal. The new reader discards a line without a memory grant.
    Event input() {
        if (!interrupted_)
            return request(service(Slot::terminal), message(TerminalOp::input));
        auto call = message(TerminalOp::hidden_line);
        copy_string(call.text, sizeof(call.text),
                    "\nHidden input interrupted. Press Enter to resume. ");
        call.length = length(call.text);
        auto event = request(service(Slot::terminal), call);
        if (event.status == Status::ok || event.status == Status::too_large)
            interrupted_ = false;
        return event;
    }

    static bool required() { return bool(service(Slot::identity)); }

    void open() {
        if (!required())
            return;
        report(sessions_.open());
        line("Use 'accounts' to check setup, 'enroll USER' on a fresh disk or 'login USER'.");
    }

    bool active() const { return !required() || bool(sessions_.current()); }

    bool administrator() const {
        if (!required())
            return true;
        const auto actor = sessions_.current();
        return actor && actor->administrator;
    }

    bool command(const char *name, char *args, bool detached) {
        if (equal(name, "id")) {
            if (*args)
                report(Status::invalid);
            else
                show();
            return true;
        }

        static constexpr struct {
            const char *name;
            Op op;
        } commands[] = {
            {"accounts", Op::state},     {"enroll", Op::enroll},   {"login", Op::login},
            {"logout", Op::logout},      {"passwd", Op::password}, {"useradd", Op::add_user},
            {"groupadd", Op::add_group}, {"join", Op::join},       {"disable", Op::disable}};

        for (auto entry : commands) {
            if (equal(name, entry.name)) {
                execute(entry.op, args, detached);
                return true;
            }
        }
        return false;
    }
};
} // namespace shell
