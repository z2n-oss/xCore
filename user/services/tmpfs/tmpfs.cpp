#include "client/lifecycle.hpp"
#include "protocol/fault.hpp"
#include "services/service_loop.hpp"
#include "tmpfs.hpp"
#include <xc/objects.hpp>

using namespace services;

int app_main(const abi::Startup &self) {
    auto memory = Mapping::map(service(Slot::storage), true);
    if (!memory || !self.archive)
        return 1;
    const auto &archive = *reinterpret_cast<const boot::Archive *>(self.archive);
    fs::FileSystem files(*memory->data<fs::Store>(), archive);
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
        Message out{};
        auto status = files.handle(e.message, out);
        loop.respond(e.token(), status, out);
    }
}
