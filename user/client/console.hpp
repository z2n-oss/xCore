#pragma once
#include "discovery.hpp"
#include "protocol/terminal.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/text.hpp>

namespace services {
inline Status print_bytes(const char *s, usize bytes, bool newline = false) {
    while (bytes || newline) {
        auto m = message(TerminalOp::print);
        m.length = min(bytes, abi::max_text);
        memcpy(m.text, s, m.length);
        s += m.length;
        bytes -= m.length;
        if (newline && m.length < abi::max_text) {
            m.text[m.length++] = '\n';
            newline = false;
        }
        auto status = request(service(Slot::terminal), m).status;
        if (status != Status::ok)
            return status;
    }
    return Status::ok;
}

inline Status print(const char *s) {
    return print_bytes(s, length(s));
}

inline void line(const char *s) {
    (void)print_bytes(s, length(s), true);
}

inline void report(Status status) {
    if (status != Status::ok)
        line(Text<128>{}.append("error: ").append(describe(status)).c_str());
}
} // namespace services
