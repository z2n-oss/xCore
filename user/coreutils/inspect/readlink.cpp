#include "coreutils/command.hpp"

using namespace services;

int app_main(const abi::Startup &startup) {
    constexpr auto syntax = "readlink PATH";
    cli::Arguments args(startup);
    if (args.empty())
        return cli::usage(syntax);
    char path[fs::max_path];
    const auto target = args.target();
    if (!target)
        return cli::finish(target.error());
    if (!args.empty())
        return cli::usage(syntax);
    const auto count = fs::readlink(*target, path, sizeof(path));
    return cli::finish(count ? print_bytes(path, *count, true) : count.error());
}
