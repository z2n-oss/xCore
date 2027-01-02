#include "client/console.hpp"

using namespace services;

int app_main(const abi::Startup &self) {
    println("Hello, {}!  pid={} cpu={}", self.arguments()[0] ? self.arguments() : "xCore",
            environment().pid, cpu());
    return 0;
}
