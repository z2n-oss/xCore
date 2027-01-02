#include "coreutils/command.hpp"

using namespace services;

int app_main(const abi::Startup &startup) {
    cli::Arguments args(startup);
    if (!args.empty())
        return cli::usage("df");
    const auto root = service(Slot::root);
    if (!service(Slot::identity) || !root)
        return cli::finish(Status::unavailable);
    const auto response = request(root, message(FileOp::volume));
    if (response.status != Status::ok)
        return cli::finish(response.status);
    const auto &info = response.message.args;
    if (response.message.length || info[0] > 1 || info[1] > 1)
        return cli::finish(Status::invalid);
    return cli::finish(println("/ ext2 {} {} free_blocks={} free_inodes={}",
                               info[0] ? "read-only" : "writable", info[1] ? "dirty" : "clean",
                               info[2], info[3]));
}
