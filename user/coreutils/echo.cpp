#include "command.hpp"

int app_main(const xc::abi::Startup &startup) {
    using namespace services;
    cli::Arguments args(startup);
    const bool newline = !args.take("-n");
    char storage[abi::max_args];
    TextWriter output(storage);
    bool first = true;
    while (!args.empty()) {
        const auto part = args.word();
        if (!part)
            return cli::finish(part.error());
        if (!first)
            output.append(' ');
        output.append(*part);
        first = false;
    }
    if (output.truncated())
        return cli::finish(Status::too_large);
    return cli::finish(print_bytes(output.c_str(), output.size(), newline));
}
