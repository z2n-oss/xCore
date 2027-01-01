#pragma once
#include "discovery.hpp"
#include "protocol/terminal.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/format.hpp>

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

// Bound each formatted diagnostic to two terminal messages. Larger
// streams go through print_bytes directly.
using Diagnostic = Text<2 * abi::max_text>;

inline void line(const Diagnostic &text) {
    if (text.truncated())
        return line("error: diagnostic too long");
    (void)print_bytes(text.c_str(), text.size(), true);
}

template <Format Pattern, class... Args> void line(Args... values) {
    Diagnostic text;
    line(format_to<Pattern>(text, values...));
}

inline void report(Status status) {
    if (status != Status::ok)
        line<"error: {}">(describe(status));
}
} // namespace services
