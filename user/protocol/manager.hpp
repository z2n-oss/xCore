#pragma once
#include "message.hpp"

namespace services {
struct JobId {
    u64 value{};
};

enum class ManagerOp : u32 {
    // Argument 0 selects foreground (0) or background (1). Argument 1
    // holds a monotonically increasing nonzero foreground job number.
    // Argument 2 carries the caller's nine-bit creation mask.
    // Argument 3 counts the packed command and directory bytes.
    run = 2,
    list_tasks = 3,
    kill = 4,
    shutdown = 5,
    ready = 21,
    unit_status = 22,
    unit_start = 23,
    unit_stop = 24,
    unit_restart = 25,
    // A previous PID in argument 0 excludes that incarnation. Zero
    // accepts the currently running instance as well as a replacement.
    wait_ready = 26,
    // Argument 1 names this shell's foreground job. The run reply still
    // reports the child's exit, even if its interrupt was accepted.
    interrupt = 29,
    attach = 30,
    unit_terminate = 31
};

inline constexpr u64 stop_requested = 1;
inline constexpr u64 forced_exit = 137;
} // namespace services
