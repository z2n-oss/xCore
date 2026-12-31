#pragma once
#include "message.hpp"

namespace services {
enum class ManagerOp : u32 {
    run = 2,
    list_tasks = 3,
    kill = 4,
    shutdown = 5,
    ready = 21,
    unit_status = 22,
    unit_start = 23,
    unit_stop = 24,
    unit_restart = 25,
    wait_replacement = 26
};

inline constexpr u64 stop_requested = 1;
} // namespace services
