#include "coreutils/command.hpp"
#include "client/account_directory.hpp"
#include "client/account_display.hpp"

using namespace services;

int app_main(const abi::Startup &startup) {
    cli::Arguments args(startup);
    if (!args.empty())
        return cli::usage("groups");
    identity::Sessions sessions;
    if (const auto rc = sessions.open(); rc != Status::ok)
        return cli::finish(rc);
    const auto actor = sessions.current();
    if (!actor)
        return cli::finish(actor.error());

    // Membership comes from this login. Resolve only the public names.
    Text<abi::max_text> text;
    for (usize i = 0; i <= actor->count; ++i) {
        const auto gid = i ? actor->groups[i - 1] : actor->gid;
        const auto group = identity::directory::lookup({identity::Lookup::group_id, gid});
        if (!group)
            return cli::finish(group.error());
        if (const auto rc = identity::reserve_field(text, identity::name_size); rc != Status::ok)
            return cli::finish(rc);
        if (i)
            text.append(' ');
        text.append(group->name);
    }
    return cli::finish(println(text));
}
