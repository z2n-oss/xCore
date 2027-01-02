#pragma once
#include "message.hpp"

namespace services {
// Control readers share one slot. Input ends at the first CR or LF and
// reports a typeahead overrun with too_large after the retained prefix.
// A watch succeeds with an empty reply for one Ctrl+C.
enum class TerminalOp : u32 { print = 0, input = 1, watch_interrupt = 28, hidden_line };

// A control reader lends one bounded destination in a temporary page.
// The request contains a public prompt and the destination offset.
// Transmit it only after arming the reader. The completion contains
// only status. With no page, discard the line to resynchronize after
// terminal loss. No line bytes enter either ring.
struct HiddenLine {
    u32 used{};
    u8 bytes[128]{};

    void clear() {
        auto *p = reinterpret_cast<volatile u8 *>(this);
        for (usize i = 0; i < sizeof(*this); ++i)
            p[i] = 0;
    }

    Bytes view() const { return {bytes, used}; }
};
} // namespace services
