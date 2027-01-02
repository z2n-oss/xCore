#include "coreutils/command.hpp"

using namespace services;

int app_main(const abi::Startup &startup) {
    constexpr auto syntax = "stat PATH";
    cli::Arguments args(startup);
    if (args.empty())
        return cli::usage(syntax);
    const auto target = args.target();
    if (!target)
        return cli::finish(target.error());
    if (!args.empty())
        return cli::usage(syntax);
    const auto node = fs::attributes(*target);
    if (!node)
        return cli::finish(node.error());
    return cli::finish(println("inode={} uid={} gid={} mode={:04o} links={} size={}", node->inode,
                               node->uid, node->gid, node->mode & 07777, node->links, node->size));
}
