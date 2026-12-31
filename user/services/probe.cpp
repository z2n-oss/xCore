#include "client/files.hpp"
#include "protocol/echo.hpp"
#include <xc/events.hpp>
#include <xc/text.hpp>

using namespace services;

// A short-lived job. The service manager observes completion through the
// ordinary process exit event. It needs neither a listener nor a timer thread.
int app_main(const abi::Startup &) {
    const auto directory = fs::stat("/tmp");
    if (!directory || !directory->directory)
        return 1;
    auto ping = message(EchoOp::ping);
    ping.args[0] = environment().pid;
    const auto response = request(service(Slot::echo), ping);
    return response.status != Status::ok || response.message.args[0] != environment().pid ? 2 : 0;
}
