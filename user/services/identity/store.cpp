#include "store.hpp"
#include "client/files.hpp"
#include "client/file_io.hpp"
#include <xc/heap.hpp>

namespace services::identity::store {
namespace {
fs::Target file(const char *name) {
    return {service(Slot::root), name, Slot::root};
}

Result<UniqueHandle> open(const char *name, u64 flags) {
    const auto target = file(name);
    auto handle = create_lease(target.port);
    if (!handle)
        return std::unexpected(handle.error());
    if (const auto rc = fs::open(target, handle->get(), flags); rc != Status::ok)
        return std::unexpected(rc);
    return handle;
}

// The serialized snapshot, its parsed tables and a transfer mapping may
// coexist. Do not let a corrupt extent consume the guest's whole budget.
Status image(usize bytes, auto use) {
    if (!bytes || bytes > (statistics().free_pages / 4) * page_size)
        return bytes ? Status::limit : Status::bad_image;
    UniqueResource<void *, free_bytes> memory{allocate_bytes(bytes)};
    if (!memory)
        return Status::no_memory;
    ScopeExit clear{[&] { wipe(memory.get(), bytes); }};
    return use(static_cast<u8 *>(memory.get()));
}

Status transfer(Handle lease, FileOp op, void *data, usize size) {
    auto result = fs::transfer(service(Slot::root), lease, op, data, size, 0);
    if (!result)
        return result.error();
    return result->count == size ? Status::ok : Status::bad_image;
}
} // namespace

Status load(Accounts &accounts) {
    // A previous writer may have retired after an interrupted exchange.
    // Do not publish a view until the owner confirms its checkpoint.
    if (const auto rc = fs::sync(service(Slot::root)); rc != Status::ok)
        return rc;
    auto lease = open(published, fs::readable);
    if (!lease)
        return lease.error();
    const auto size = fs::extent(service(Slot::root), lease->get());
    if (!size)
        return size.error();
    return image(*size, [&](u8 *data) {
        if (const auto rc = transfer(lease->get(), FileOp::read_at, data, *size); rc != Status::ok)
            return rc;
        return accounts.decode({data, *size});
    });
}

Status save(const Accounts &accounts) {
    if (!accounts.initialized())
        return Status::denied;
    const auto size = accounts.encoded_size();
    auto rc = image(size, [&](u8 *data) {
        if (const auto encoded = accounts.encode(data, size); encoded != Status::ok)
            return encoded;
        auto lease = open(staged, fs::with_mode(fs::writable | fs::create | fs::truncate, 0600));
        if (!lease)
            return lease.error();
        return transfer(lease->get(), FileOp::write_at, data, size);
    });
    if (rc != Status::ok)
        return rc;
    // The private rename checkpoints both sides of publication inside
    // the volume owner even if this process exits during the exchange.
    return fs::rename(file(staged), file(published));
}

Status home(const User &user) {
    auto call = message(FileOp::home);
    constexpr char parent[] = "/home/";
    static_assert(sizeof(parent) + name_size <= fs::path_size);
    memcpy(call.text, parent, sizeof(parent) - 1);
    if (!copy_string(call.text + sizeof(parent) - 1, name_size, user.name))
        return Status::invalid;
    call.args[0] = user.uid;
    call.args[1] = user.gid;
    const auto port = service(Slot::root);
    const auto rc = request(port, call).status;
    return rc == Status::ok ? fs::sync(port) : rc;
}
} // namespace services::identity::store
