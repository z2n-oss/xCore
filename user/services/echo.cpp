#include "service_loop.hpp"
#include "client/lifecycle.hpp"
#include "protocol/echo.hpp"
#include "protocol/fault.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

using namespace services;

int app_main(const abi::Startup &) {
    ServiceLoop loop;
    if (!announce_ready())
        return 1;
    Status duplicate = Status::invalid;
    for (;;) {
        Event e;
        if (loop.wait(e) != Status::ok)
            return 1;
        if (stopping(e))
            return loop.flush() == Status::ok ? 0 : 1;
        if (e.kind != Kind::request)
            return 1;
        UniqueHandle memory(e.memory);
        if (FaultOp(e.message.op) == FaultOp::crash) {
            if (e.badge == u32(Badge::control))
                __builtin_trap();
            loop.respond(e.token(), Status::denied);
            continue;
        }
        switch (EchoOp(e.message.op)) {
        case EchoOp::ping:
            loop.respond(e.token(), Status::ok, e.message);
            break;
        case EchoOp::check_memory: {
            auto read = Mapping::map(memory.get());
            auto write = Mapping::map(memory.get(), true);
            if (!read || write != std::unexpected(Status::denied) ||
                read->protect(Access::read_write) != Status::denied) {
                loop.respond(e.token(), Status::denied);
                break;
            }
            Message response{};
            response.args[0] = *read->data<u64>();
            response.args[1] = u64(write.error());
            loop.respond(e.token(), Status::ok, response);
            break;
        }
        case EchoOp::write_memory: {
            auto region = Mapping::map(memory.get(), true);
            if (!region) {
                loop.respond(e.token(), region.error());
                break;
            }
            auto &word = *region->data<u32>();
            __atomic_store_n(&word, u32(e.message.args[0]), __ATOMIC_RELEASE);
            wake_word(word);
            loop.respond(e.token());
            break;
        }
        case EchoOp::duplicate:
            if (reply(e.token()) == Status::ok)
                duplicate = reply(e.token());
            break;
        case EchoOp::last_duplicate: {
            Message response{};
            response.args[0] = u64(duplicate);
            loop.respond(e.token(), Status::ok, response);
            break;
        }
        default:
            loop.respond(e.token(), Status::unsupported);
        }
    }
}
