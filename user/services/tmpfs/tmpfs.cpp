#include "client/lifecycle.hpp"
#include "client/credentials.hpp"
#include "protocol/fault.hpp"
#include "services/service_loop.hpp"
#include "request.hpp"
#include <xc/objects.hpp>

using namespace services;

namespace {
// No new lease can bind to a detached name. One positive query arms a
// last-drop event. Recheck the other modes after the hint or a restart.
void collect(fs::Tree &tree, u64 stop = 0) {
    tree.collect(
        [](u64 id) {
            for (u64 access = 1; access <= fs::access_mask; ++access) {
                auto used = leased(fs::FileKey::ram(id, access).value);
                if (!used || *used)
                    return true;
            }
            return false;
        },
        stop);
}

Result<Message> serve(fs::Tree &tree, const boot::Archive &archive,
                      const identity::Sessions &sessions, const Event &event) {
    const auto &call = event.message;
    const auto op = FileOp(call.op);
    const auto handle = Handle{call.args[0]};
    const auto by_handle = fs::by_handle(op) || fs::lease_control(op);
    identity::Credentials caller;
    if (!by_handle && op != FileOp::sync) {
        const auto actor = sessions.resolve(event.token());
        if (actor)
            caller = *actor;
        else if (actor.error() != Status::denied || !fs::public_archive(call))
            return std::unexpected(actor.error());
    }
    fs::FileSystem files(tree, archive, caller);
    if (op == FileOp::open) {
        if (event.memory || call.length || call.text[fs::path_size - 1])
            return std::unexpected(Status::invalid);
        const auto status = files.open(call.text, call.args[1], [&](fs::FileKey key) {
            const auto bound = lease_key(event.token(), handle, key.value);
            return bound ? Status::ok : bound.error();
        });
        if (status != Status::ok)
            return std::unexpected(status);
        return Message{};
    }
    if (!by_handle)
        return fs::handle(files, call);

    const auto key = lease_key(event.token(), handle);
    if (!key)
        return std::unexpected(key.error());
    if (fs::lease_control(op)) {
        if (!fs::valid_lease_control(call, event.memory))
            return std::unexpected(Status::invalid);
        if (op == FileOp::clear)
            return fs::edited(files.clear(fs::FileKey{*key}));
        return fs::attributes(files.attributes(fs::FileKey{*key}));
    }
    return fs::transfer_request(files, fs::FileKey{*key}, event);
}
} // namespace

int app_main(const abi::Startup &) {
    auto memory = Mapping::map(service(Slot::storage), true);
    const auto &self = environment();
    if (!memory || !self.view)
        return 1;
    const auto archive = boot::Archive::view(self.view, self.view_bytes);
    if (!archive.count())
        return 1;
    auto tree = fs::Tree::attach({memory->data(), memory->size()});
    if (!tree)
        return 1;
    identity::Sessions sessions;
    if (sessions.open() != Status::ok)
        return 1;
    ServiceLoop loop;
    if (!announce_ready())
        return 1;
    collect(*tree);
    for (;;) {
        Event e;
        if (loop.wait(e) != Status::ok)
            return 1;
        if (stopping(e))
            return loop.flush() == Status::ok ? 0 : 1;
        if (e.kind == Kind::lease_expired) {
            collect(*tree);
            continue;
        }
        if (e.kind != Kind::request)
            return 1;
        UniqueHandle attached(e.memory);
        if (FaultOp(e.message.op) == FaultOp::crash && e.badge == u32(Badge::control))
            __builtin_trap();
        const auto prior = tree->detached();
        if (auto response = serve(*tree, archive, sessions, e)) {
            if (tree->detached() != prior)
                collect(*tree, prior);
            loop.respond(e.token(), Status::ok, *response);
        } else {
            loop.respond(e.token(), response.error());
        }
    }
}
