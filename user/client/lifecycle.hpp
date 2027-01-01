#pragma once
#include "discovery.hpp"
#include "protocol/manager.hpp"
#include <xc/events.hpp>

namespace services {
// The management port may be briefly unpublished. Reconnect only for
// identity-bound handshakes that are safe across a replacement.
class Reconnect {
    Deadline limit_;
    u64 delay_{1};

  public:
    [[nodiscard]] bool pause() {
        if (!limit_.finite())
            limit_ = Deadline::after(5000);
        const auto remaining = limit_.remaining();
        if (!remaining)
            return false;
        sleep_ms(min(delay_, remaining));
        delay_ *= 2;
        return true;
    }
};

inline bool announce_ready() {
    Reconnect reconnect;
    for (;;) {
        const auto result = request(service(Slot::manager), message(ManagerOp::ready));
        if (result.status != Status::peer_closed || !reconnect.pause())
            return result.status == Status::ok;
    }
}

constexpr bool stopping(const Event &e) {
    return e.kind == Kind::notification && (e.message.args[0] & stop_requested);
}

} // namespace services
