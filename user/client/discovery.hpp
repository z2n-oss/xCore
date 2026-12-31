#pragma once
#include "protocol/startup.hpp"
#include <xc/syscall.hpp>

namespace services {
[[nodiscard]] inline xc::Handle service(Slot slot) {
    return xc::environment().handles[index(slot)];
}
} // namespace services
