#include "directory.hpp"
#include "store.hpp"
#include "client/lifecycle.hpp"
#include "protocol/fault.hpp"
#include "protocol/sessions.hpp"
#include <xc/heap.hpp>

namespace services::identity {
namespace {
bool needs_proof(Op op) {
    return op == Op::enroll || op == Op::login || op == Op::password || op == Op::add_user;
}

Status read_proof(Op op, Handle handle, Proof &out) {
    if (!handle)
        return needs_proof(op) ? Status::invalid : Status::ok;
    if (!needs_proof(op))
        return Status::invalid;
    auto view = Mapping::create({.length = page_size, .memory = handle, .access = Access::read});
    if (!view)
        return view.error();
    memcpy(&out, view->data(), sizeof(out));
    if (out.current.used > password_max || out.replacement.used > password_max ||
        out.confirmation.used > password_max)
        return Status::invalid;
    if (op != Op::login &&
        (out.replacement.used != out.confirmation.used ||
         memcmp(out.replacement.bytes, out.confirmation.bytes, out.replacement.used)))
        return Status::invalid;
    return Status::ok;
}

class Issuer {
    Projection sessions_;
    Accounts accounts_;
    u64 version_{};
    bool healthy_{};

    Status changed() {
        const auto version = sessions_.change_directory();
        if (!version)
            return version.error();
        version_ = *version;
        return Status::ok;
    }

    // No other request can observe a tentative change. If durability
    // becomes uncertain, retire this writer and reload the published file.
    Status commit() {
        healthy_ = false;
        if (const auto rc = store::save(accounts_); rc != Status::ok)
            return rc;
        if (const auto rc = changed(); rc != Status::ok)
            return rc;
        healthy_ = true;
        return Status::ok;
    }

    // Positive queries arm a final-drop notification. Re-arm after any
    // issuer replacement even when the active login did not change.
    Status recheck() {
        if (const auto subject = sessions_.console()) {
            const auto live = leased(subject.revision);
            if (!live)
                return live.error();
            if (!*live)
                sessions_.revoke(subject);
        }
        return Status::ok;
    }

    Status install(const Event &event, Subject previous, const User &user) {
        const auto token = event.token();
        if (const auto rc = store::home(user); rc != Status::ok)
            return rc;
        const auto count = accounts_.supplementary(user.uid, nullptr, 0);
        if (!count)
            return count.error();
        UniqueResource<u32 *, free_bytes> groups;
        if (*count) {
            groups.reset(static_cast<u32 *>(allocate_bytes(sizeof(u32) * *count)));
            if (!groups)
                return Status::no_memory;
            if (const auto n = accounts_.supplementary(user.uid, groups.get(), *count); !n)
                return n.error();
        }
        const auto grant = environment().authority;
        const auto next = reserve_subject(grant);
        if (!next)
            return next.error();
        const auto key = lease_key(token, Handle{event.message.args[1]}, next->revision);
        if (!key)
            return key.error();
        const auto alive = leased(*key);
        if (!alive || !*alive)
            return alive ? Status::cancelled : alive.error();
        // Retain the watch before publication so a replacement can
        // clean up a lost shell even if the original reply was lost.
        sessions_.track_console(*next);
        const Credentials credentials{*next,  user.uid,           user.gid, groups.get(),
                                      *count, user.administrator, user.name};
        if (const auto rc = sessions_.publish(credentials); rc != Status::ok)
            return rc;
        const auto installed = issue_subject(grant, token, previous, *next);
        if (!installed) {
            sessions_.revoke(*next);
            return installed.error();
        }
        sessions_.revoke(previous);
        sessions_.succeeded();
        return Status::ok;
    }

    Status change(const Event &event, Subject previous, const Credentials *actor,
                  const Proof &proof) {
        const auto &call = event.message;
        const auto op = Op(call.op);
        const auto *name = call.text;
        if (op == Op::logout) {
            // Revocation is the logout commit point. If the issuer dies
            // now the stale subject is already inert, including in children.
            // A retry can clear it or a fresh login can replace it.
            sessions_.revoke(previous);
            const auto result = issue_subject(environment().authority, event.token(), previous, {});
            return result ? Status::ok : result.error();
        }
        if (op == Op::enroll || op == Op::login) {
            if (actor)
                return Status::busy;
            if (sessions_.throttled(clock_ns()))
                return Status::busy;
            const auto user = op == Op::login ? accounts_.authenticate(name, proof.current.view())
                                              : accounts_.enroll(name, proof.replacement.view());
            if (!user) {
                if (user.error() == Status::denied)
                    sessions_.failed(clock_ns());
                return user.error();
            }
            if (op == Op::enroll) {
                if (const auto rc = commit(); rc != Status::ok)
                    return rc;
            }
            return install(event, previous, *accounts_.user(*user));
        }
        if (!actor)
            return Status::denied;
        if (op == Op::password) {
            if (sessions_.throttled(clock_ns()))
                return Status::busy;
            const auto rc =
                accounts_.rotate(actor->uid, proof.current.view(), proof.replacement.view());
            if (rc == Status::denied)
                sessions_.failed(clock_ns());
            if (rc != Status::ok)
                return rc;
            sessions_.succeeded();
            return commit();
        }
        if (!actor->administrator)
            return Status::denied;
        if (op == Op::add_user) {
            if (call.args[0] > 1)
                return Status::invalid;
            const auto uid = accounts_.create(name, proof.replacement.view(), bool(call.args[0]));
            if (!uid)
                return uid.error();
            if (auto rc = commit(); rc != Status::ok)
                return rc;
            return store::home(*accounts_.user(*uid));
        }
        if (op == Op::add_group) {
            const auto group = accounts_.add_group(name);
            return group ? commit() : group.error();
        }
        const auto *user = accounts_.user(name);
        if (!user)
            return Status::missing;
        if (op == Op::join) {
            const auto *group = accounts_.group(name + name_size);
            if (!group)
                return Status::missing;
            auto rc = accounts_.join(user->uid, group->gid);
            return rc == Status::ok ? commit() : rc;
        }
        if (op == Op::disable) {
            const auto uid = user->uid;
            if (auto rc = accounts_.disable(uid); rc != Status::ok)
                return rc;
            sessions_.revoke_user(uid);
            return commit();
        }
        return Status::unsupported;
    }

    Result<Message> serve(const Event &event) {
        const auto &call = event.message;
        const auto subject = request_subject(event.token());
        if (!subject)
            return std::unexpected(subject.error());
        auto actor = sessions_.lookup(*subject);
        if (call.op >= u32(Lookup::user_id) && call.op <= u32(Lookup::members)) {
            if (!actor || event.memory)
                return std::unexpected(Status::denied);
            return lookup(accounts_, call, version_);
        }
        if (event.badge != u32(Badge::control))
            return std::unexpected(Status::denied);
        if (call.op == u32(FaultOp::crash))
            __builtin_trap();
        const auto op = Op(call.op);
        if (call.length || call.text[name_size - 1] || call.text[2 * name_size - 1])
            return std::unexpected(Status::invalid);
        if (op == Op::state) {
            Message state{};
            state.args[0] = accounts_.initialized();
            state.args[1] = sessions_.throttled(clock_ns());
            return state;
        }
        Proof proof{};
        ScopeExit clear{[&] { proof.clear(); }};
        if (const auto rc = read_proof(op, event.memory, proof); rc != Status::ok)
            return std::unexpected(rc);
        const auto before = version_;
        const auto rc = change(event, *subject, actor ? &*actor : nullptr, proof);
        Message response{};
        if (rc != Status::ok) {
            if (version_ == before || (op != Op::enroll && op != Op::add_user))
                return std::unexpected(rc);
            response.args[0] = -i32(rc);
        }
        return response;
    }

  public:
    explicit Issuer(Projection view) : sessions_(view) {}

    int run() {
        if (!sessions_ || !environment().authority || recheck() != Status::ok ||
            store::load(accounts_) != Status::ok || changed() != Status::ok || !announce_ready())
            return 1;
        healthy_ = true;
        EventLoop loop;
        while (healthy_) {
            // The same thread may need an exclusive store exchange. Save
            // the current CQ prefix first and reply without a pending SQE.
            Event events[abi::depth];
            if (loop.wait(events[0]) != Status::ok)
                return 1;
            usize n = 1;
            while (n < abi::depth && loop.try_pop(events[n]))
                ++n;
            for (usize i = 0; i < n && healthy_; ++i) {
                auto &event = events[i];
                if (stopping(event))
                    return 0;
                if (event.kind == Kind::lease_expired) {
                    if (recheck() != Status::ok)
                        return 1;
                    continue;
                }
                if (event.kind != Kind::request)
                    return 1;
                UniqueHandle grant(event.memory);
                const auto result = serve(event);
                const auto rc = result ? reply(event.token(), Status::ok, *result)
                                       : reply(event.token(), result.error());
                if (rc != Status::ok && rc != Status::denied)
                    return 1;
            }
        }
        return 1;
    }
};
} // namespace
} // namespace services::identity

int app_main(const xc::abi::Startup &) {
    using namespace services;
    auto memory = Mapping::map(service(Slot::sessions), true);
    if (!memory)
        return 1;
    return identity::Issuer({memory->data(), memory->size()}).run();
}
