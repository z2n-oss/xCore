#include "edit.hpp"

int app_main(const xc::abi::Startup &startup) {
    using namespace services;
    constexpr auto syntax = "ln [-s] TARGET LINK";
    cli::Arguments args(startup);
    const bool symbolic = args.take("-s");
    (void)args.take("--");
    if (!symbolic)
        return cli::pair(args, fs::link, syntax);

    // A relative target belongs to the link's parent. Preserve it verbatim.
    if (args.empty())
        return cli::usage(syntax);
    const auto raw = args.word();
    if (!raw)
        return cli::finish(raw.error());
    if (!**raw || args.empty())
        return cli::usage(syntax);
    const auto link = args.target();
    if (!link)
        return cli::finish(link.error());
    if (!args.empty())
        return cli::usage(syntax);
    return cli::finish(fs::symlink(*raw, *link));
}
