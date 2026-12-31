#pragma once
#include "discovery.hpp"
#include "protocol/manager.hpp"
#include <xc/events.hpp>

namespace services {
inline bool announce_ready() {
    return request(service(Slot::manager), message(ManagerOp::ready)).status == Status::ok;
}

constexpr bool stopping(const Event &e) {
    return e.kind == Kind::notification && (e.message.args[0] & stop_requested);
}

} // namespace services
