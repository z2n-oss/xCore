#pragma once
#include <xc/events.hpp>
#include <xc/text.hpp>
#include <xc/memory.hpp>

namespace services {
using namespace xc;

enum Slot : unsigned { manager, terminal, filesystem, echo, storage, io_ports, irq };

constexpr u32 control = 1, lifecycle = 2;
constexpr u64 stop_requested = 1;
constexpr usize tmpfs_pages = 144;

enum class Op : u32 {
    print,
    input,
    run,
    list_tasks,
    kill,
    shutdown,
    stat,
    list,
    create,
    mkdir,
    write,
    append,
    read,
    remove,
    rmdir,
    ping,
    check_memory,
    write_memory,
    duplicate,
    last_duplicate,
    crash,
    ready,
    unit_status,
    unit_start,
    unit_stop,
    unit_restart,
    wait_replacement
};

constexpr Message message(Op op) {
    Message m{};
    m.op = u32(op);
    return m;
}

inline Handle service(Slot slot) {
    return environment().handles[slot];
}

inline bool announce_ready() {
    return request(service(manager), message(Op::ready)).status == Status::ok;
}

constexpr bool stopping(const Event &e) {
    return e.kind == Kind::notification && (e.message.args[0] & stop_requested);
}

inline Status print_bytes(const char *s, usize bytes) {
    while (bytes) {
        auto m = message(Op::print);
        m.length = min(bytes, abi::max_text);
        memcpy(m.text, s, m.length);
        auto status = request(service(terminal), m).status;
        if (status != Status::ok)
            return status;
        s += m.length;
        bytes -= m.length;
    }
    return Status::ok;
}

inline Status print(const char *s) {
    return print_bytes(s, length(s));
}

inline void line(const char *s) {
    Text<256> text;
    text.append(s).append('\n');
    print(text.c_str());
}

inline void report(Status status) {
    if (status != Status::ok)
        line(Text<128>{}.append("error: ").append(describe(status)).c_str());
}
} // namespace services
