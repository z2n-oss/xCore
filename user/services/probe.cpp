#include "client/discovery.hpp"
#include "protocol/files.hpp"
#include "protocol/echo.hpp"
#include <xc/events.hpp>
#include <xc/text.hpp>

using namespace services;

// A short-lived job. The service manager observes completion through the
// ordinary process exit event. It needs neither a listener nor a timer thread.
int app_main(const abi::Startup &) {
    auto stat = message(FileOp::stat);
    copy_string(stat.text, sizeof(stat.text), "/tmp");
    auto directory = request(service(Slot::filesystem), stat);
    if (directory.status != Status::ok || !directory.message.args[0])
        return 1;
    auto ping = message(EchoOp::ping);
    ping.args[0] = environment().pid;
    const auto response = request(service(Slot::echo), ping);
    return response.status != Status::ok || response.message.args[0] != environment().pid ? 2 : 0;
}
