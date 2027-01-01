#include "client/console.hpp"

using namespace services;

int app_main(const abi::Startup &self) {
    Text<240> output;
    output.append("Hello, ")
        .append(self.args[0] ? self.args : "xCore")
        .append("!  pid=")
        .decimal(environment().pid)
        .append(" cpu=")
        .decimal(cpu());
    line(output.c_str());
    return 0;
}
