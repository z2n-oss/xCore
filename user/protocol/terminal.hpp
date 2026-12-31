#pragma once
#include "message.hpp"

namespace services {
// Control readers share one slot. Input ends at the first CR or LF and
// reports a typeahead overrun with too_large after the retained prefix.
// A watch succeeds with an empty reply for one Ctrl+C.
enum class TerminalOp : u32 { print = 0, input = 1, watch_interrupt = 28 };
} // namespace services
