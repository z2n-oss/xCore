#include "coreutils/command.hpp"
#include "client/credentials.hpp"

using namespace services;

int app_main(const abi::Startup &startup) {
    cli::Arguments args(startup);
    if (!args.empty())
        return cli::usage("whoami");
    identity::Sessions sessions;
    if (const auto rc = sessions.open(); rc != Status::ok)
        return cli::finish(rc);
    const auto actor = sessions.current();
    if (!actor)
        return cli::finish(actor.error());
    return cli::finish(print_bytes(actor->name, length(actor->name), true));
}
