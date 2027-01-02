#include "client/console.hpp"

using namespace services;

int app_main(const abi::Startup &self) {
    println("Hello, {}!  pid={} cpu={}", self.args[0] ? self.args : "xCore", environment().pid,
            cpu());
    return 0;
}
