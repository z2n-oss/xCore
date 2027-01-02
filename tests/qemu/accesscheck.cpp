// Test archive only. Exercise the service contracts from an ordinary
// application, including one started by an account administrator.
#include "client/credentials.hpp"
#include "client/files.hpp"
#include "client/file_io.hpp"
#include "protocol/identity.hpp"

namespace {
using namespace services;

int check(Subject inherited) {
    identity::Sessions sessions;
    if (sessions.open() != Status::ok)
        return 1;
    const auto actor = sessions.current();
    if (!actor || actor->subject != inherited || !actor->uid || !actor->gid)
        return 2;
    if (service(Slot::device) || service(Slot::block) || service(Slot::volume_state) ||
        service(Slot::manager) || environment().authority)
        return 3;
    const auto write = Mapping::map(service(Slot::sessions), true);
    if (write || write.error() != Status::denied)
        return 4;
    const auto denied = [](Slot slot, const Message &call) {
        return request(service(slot), call).status == Status::denied;
    };
    if (!denied(Slot::terminal, message(TerminalOp::input)) ||
        !denied(Slot::terminal, message(TerminalOp::hidden_line)))
        return 5;
    auto group = message(identity::Op::add_group);
    copy_string(group.text, sizeof(group.text), "unassigned");
    if (!denied(Slot::identity, group) || !denied(Slot::identity, message(identity::Op::state)))
        return 6;
    auto home = message(FileOp::home);
    home.args[0] = actor->uid;
    home.args[1] = actor->gid;
    copy_string(home.text, sizeof(home.text), "/home/unassigned");
    auto account = message(FileOp::read);
    copy_string(account.text, sizeof(account.text), "/etc/accounts");
    if (!denied(Slot::root, home) || !denied(Slot::root, account))
        return 7;
    auto path = message(FileOp::read);
    copy_string(path.text, sizeof(path.text), "/home/alice/../../public");
    if (!actor->administrator && !denied(Slot::root, path))
        return 8;
    if (!fs::stat("/home") || !fs::stat("/tmp"))
        return 9;
    if (!actor->administrator) {
        const auto target = fs::resolve("/public");
        if (!target)
            return 12;
        const auto file = fs::open(*target, fs::readable);
        if (!file || fs::clear(target->port, file->lease.get()) != Status::denied)
            return 13;
    }
    return 0;
}
} // namespace

int app_main(const xc::abi::Startup &) {
    const auto inherited = current_subject();
    if (!inherited || !*inherited)
        return 10;
    if (auto rc = check(*inherited))
        return rc;
    const auto pid = fork_process();
    if (!pid)
        return 11;
    if (!*pid)
        exit_process(check(*inherited));
    const auto child = wait_process(*pid);
    if (!child || child->vector != -1)
        return 12;
    return child->code ? 20 + child->code : 66;
}
