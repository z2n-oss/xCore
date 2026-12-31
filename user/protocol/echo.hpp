#pragma once
#include "message.hpp"

namespace services {
enum class EchoOp : u32 {
    ping = 15,
    check_memory = 16,
    write_memory = 17,
    duplicate = 18,
    last_duplicate = 19
};
} // namespace services
