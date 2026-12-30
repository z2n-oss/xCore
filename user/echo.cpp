#include "protocol.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

using namespace services;

int app_main(const abi::Startup &) {
    EventLoop loop;
    if (!announce_ready())
        return 1;
    Status duplicate = Status::invalid;
    for (;;) {
        Event e;
        if (loop.wait(e) != Status::ok)
            return 1;
        if (stopping(e))
            return loop.flush() == Status::ok ? 0 : 1;
        if (e.kind == Kind::rejected_reply && e.status == Status::denied)
            continue; // The client has gone away.
        if (e.kind != Kind::request)
            return 1;
        UniqueHandle memory(e.memory);
        switch (Op(e.message.op)) {
        case Op::ping:
            if (loop.post_reply(e.token, Status::ok, e.message) != Status::ok)
                return 1;
            break;
        case Op::check_memory: {
            auto read = Mapping::map(memory.get());
            auto write = Mapping::map(memory.get(), true);
            if (!read || write != std::unexpected(Status::denied) ||
                read->protect(Access::read_write) != Status::denied) {
                reply(e.token, Status::denied);
                break;
            }
            Message response{};
            response.args[0] = *read->data<u64>();
            response.args[1] = u64(write.error());
            reply(e.token, Status::ok, response);
            break;
        }
        case Op::write_memory: {
            auto region = Mapping::map(memory.get(), true);
            if (!region) {
                reply(e.token, region.error());
                break;
            }
            auto &word = *region->data<u32>();
            __atomic_store_n(&word, u32(e.message.args[0]), __ATOMIC_RELEASE);
            wake_word(word);
            reply(e.token);
            break;
        }
        case Op::duplicate:
            reply(e.token);
            duplicate = reply(e.token);
            break;
        case Op::last_duplicate: {
            Message response{};
            response.args[0] = u64(duplicate);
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
