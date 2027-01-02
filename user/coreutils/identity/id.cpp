#include "coreutils/command.hpp"
#include "client/account_display.hpp"

using namespace services;

int app_main(const abi::Startup &startup) {
    if (cli::has_arguments(startup))
        return cli::usage("id");
    identity::Sessions sessions;
    if (const auto rc = sessions.open(); rc != Status::ok)
        return cli::finish(rc);
    return cli::finish(identity::show_account(sessions));
}
