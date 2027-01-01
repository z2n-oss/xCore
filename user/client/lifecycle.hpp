#pragma once
#include "discovery.hpp"
#include "protocol/manager.hpp"
#include <xc/events.hpp>
#include <xc/objects.hpp>
#include <xc/memory.hpp>
#include <optional>

namespace services {
// The management port may be briefly unpublished. Reconnect only for
// identity-bound handshakes that are safe across a replacement.
class Reconnect {
    Deadline limit_;
    u64 delay_{1};

  public:
    [[nodiscard]] std::optional<Deadline> next() {
        if (!limit_.finite())
            limit_ = Deadline::after(5000);
        if (!limit_.remaining_ns())
            return {};
        auto alarm = Deadline::after(delay_);
        delay_ *= 2;
        return Deadline::at_ns(min(alarm.absolute_ns(), limit_.absolute_ns()));
    }

    [[nodiscard]] bool pause() {
        auto alarm = next();
        if (!alarm)
            return false;
        sleep_until(*alarm);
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

// A client with no receive endpoint accepts only the lifecycle signal.
struct ClientEvents {
    Status operator()(const Event &e, UniqueHandle) const {
        return stopping(e) ? Status::cancelled : Status::invalid;
    }
};
} // namespace services
