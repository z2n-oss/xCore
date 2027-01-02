#include "client/lifecycle.hpp"
#include "protocol/fault.hpp"
#include "services/service_loop.hpp"
#include "request.hpp"
#include <xc/objects.hpp>

using namespace services;

Status fs::Backing::populate(u64 offset) const {
    return populate_page(u64(base) + offset);
}

Status fs::Backing::discard(u64 offset) const {
    return discard_page(u64(base) + offset);
}

Result<u64> fs::Backing::next(u64 offset) const {
    return next_resident(u64(base) + offset).transform([&](u64 next) { return next - u64(base); });
}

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

Result<Message> serve(fs::FileSystem &files, const Event &event) {
    const auto &call = event.message;
    const auto op = FileOp(call.op);
    const auto handle = Handle{call.args[0]};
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
    if (op != FileOp::extent && op != FileOp::read_at && op != FileOp::write_at &&
        op != FileOp::append_at)
        return fs::handle(files, call);

    const auto key = lease_key(event.token(), handle);
    if (!key)
        return std::unexpected(key.error());
    if (!event.memory)
        return fs::transfer(files, {*key}, call);
    const auto count = call.args[2];
    if (count <= abi::max_text || count > INT64_MAX)
        return std::unexpected(Status::invalid);
    const auto access = op == FileOp::read_at ? Access::read_write : Access::read;
    auto page =
        Mapping::create({.length = align_up(count), .memory = event.memory, .access = access});
    if (!page)
        return std::unexpected(page.error());
    return fs::transfer(files, {*key}, call, {page->data<char>(), page->size()});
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
    fs::FileSystem files(*tree, archive);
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
        if (auto response = serve(files, e)) {
            if (tree->detached() != prior)
                collect(*tree, prior);
            loop.respond(e.token(), Status::ok, *response);
        } else {
            loop.respond(e.token(), response.error());
        }
    }
}
