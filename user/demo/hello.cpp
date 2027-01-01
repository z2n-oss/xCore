#include "client/console.hpp"

using namespace services;

int app_main(const abi::Startup &self) {
    line<"Hello, {}!  pid={} cpu={}">(self.args[0] ? self.args : "xCore", environment().pid, cpu());
    return 0;
}
