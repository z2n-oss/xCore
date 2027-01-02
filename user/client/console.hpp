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

inline void line(const char *s) {
    (void)print_bytes(s, length(s), true);
}

// Keep formatted diagnostics within two terminal messages including the newline.
using Diagnostic = Text<2 * abi::max_text>;

inline Status print(const TextWriter &text) {
    if (text.truncated())
        return Status::too_large;
    return print_bytes(text.c_str(), text.size());
}

inline Status println(const TextWriter &text) {
    if (text.truncated()) {
        line("error: diagnostic too long");
        return Status::too_large;
    }
    return print_bytes(text.c_str(), text.size(), true);
}

template <class... Args> Status print(const FormatString<Args...> &pattern, Args... values) {
    Diagnostic text;
    return print(format_to(text, pattern, values...));
}

template <class... Args> Status println(const FormatString<Args...> &pattern, Args... values) {
    Diagnostic text;
    return println(format_to(text, pattern, values...));
}

inline void report(Status status) {
    if (status != Status::ok)
        println("error: {}", describe(status));
}
} // namespace services
