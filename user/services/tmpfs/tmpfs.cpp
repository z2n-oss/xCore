#include "client/lifecycle.hpp"
#include "protocol/fault.hpp"
#include "services/service_loop.hpp"
#include "request.hpp"
#include <xc/objects.hpp>

using namespace services;

static_assert(sizeof(fs::Store) == tmpfs_backing_pages * page_size);

int app_main(const abi::Startup &self) {
    auto memory = Mapping::map(service(Slot::storage), true);
    if (!memory || !self.archive)
        return 1;
    const auto &archive = *reinterpret_cast<const boot::Archive *>(self.archive);
    if (!archive.valid(self.archive_bytes))
        return 1;
    auto tree = fs::Tree::attach(memory->data(), memory->size());
    if (!tree)
        return 1;
    fs::FileSystem files(*tree, archive);
    ServiceLoop loop;
    if (!announce_ready())
        return 1;
    for (;;) {
        Event e;
        if (loop.wait(e) != Status::ok)
            return 1;
        if (stopping(e))
            return loop.flush() == Status::ok ? 0 : 1;
        if (e.kind != Kind::request)
            return 1;
        UniqueHandle attached(e.memory);
        if (FaultOp(e.message.op) == FaultOp::crash && e.badge == u32(Badge::control))
            __builtin_trap();
        if (auto response = fs::handle(files, e.message))
            loop.respond(e.token(), Status::ok, *response);
        else
            loop.respond(e.token(), response.error());
    }
}
