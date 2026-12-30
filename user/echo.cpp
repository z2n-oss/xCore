#include "protocol.hpp"
#include <xc/objects.hpp>

using namespace services;

int app_main(const abi::Startup &) {
    EventLoop loop;
    for (;;) {
        Event e;
        if (loop.wait(e) != Status::ok)
            return 1;
        UniqueHandle memory(e.memory);
        switch (Op(e.message.op)) {
        case Op::ping:
            reply(e.token, Status::ok, e.message);
            break;
        case Op::check_memory: {
            auto read = Mapping::map(memory.get());
            auto write = Mapping::map(memory.get(), true);
            if (!read || write.status != Status::denied) {
                reply(e.token, Status::denied);
                break;
            }
            Message response{};
            response.args[0] = *read.value.data<u64>();
            response.args[1] = u64(write.status);
            reply(e.token, Status::ok, response);
            break;
        }
        case Op::crash:
            if (e.badge == control)
                __builtin_trap();
            reply(e.token, Status::denied);
            break;
        default:
            reply(e.token, Status::unsupported);
        }
    }
}
