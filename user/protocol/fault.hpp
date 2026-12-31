#pragma once
#include "message.hpp"

namespace services {
enum class FaultOp : u32 { crash = 20, revoke_io = 27 };
} // namespace services
