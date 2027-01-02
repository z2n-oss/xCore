#include "coreutils/command.hpp"

int app_main(const xc::abi::Startup &startup) {
    using namespace services;
    cli::Arguments args(startup);
    if (args.empty())
        return cli::finish(fs::sync());
    const auto target = args.target();
    if (!target)
        return cli::finish(target.error());
    if (!args.empty())
        return cli::finish(Status::invalid);
    return cli::finish(fs::sync(*target));
}
