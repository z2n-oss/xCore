#include "request.hpp"
#include "services/files/owner.hpp"
#include "services/files/transfer.hpp"

namespace services::fat32 {
namespace {
Result<Message> serve(FileSystem &files, const Event &event) {
    const auto &call = event.message;
    const auto op = FileOp(call.op);
    if (fs::by_handle(op) || op == FileOp::clear) {
        auto key = lease_key(event.token(), Handle{call.args[0]});
        if (!key)
            return std::unexpected(key.error());
        if (op == FileOp::clear) {
            if (!fs::valid_lease_control(call, event.memory))
                return std::unexpected(Status::invalid);
            return fs::edited(files.clear(*key));
        }
        return fs::transfer_request(files, *key, event);
    }
    auto names = fs::map_names(event);
    if (!names)
        return std::unexpected(names.error());
    return handle(files, event, {names->data<char>(), names->size()});
}

int run(fs::Transport &wire, SectorIO &io, fs::Backing backing) {
    Volume volume(io);
    Catalog catalog(backing);
    FileSystem files(volume, catalog);
    return fs::run_owner(wire, volume, files, serve);
}
} // namespace
} // namespace services::fat32

int app_main(const xc::abi::Startup &) {
    return services::fs::with_disk(services::fat32::run);
}
