#include "coreutils/command.hpp"

int app_main(const xc::abi::Startup &startup) {
    using namespace services;
    cli::Arguments args(startup);
    const auto word = args.word();
    if (!word)
        return cli::finish(word.error());
    const auto mode = cli::mode(*word, 03777);
    if (!mode)
        return cli::finish(mode.error());
    const auto target = args.target();
    if (!target)
        return cli::finish(target.error());
    if (!args.empty())
        return cli::finish(Status::invalid);
    return cli::finish(fs::chmod(*target, *mode));
}
