#pragma once
#include "discovery.hpp"
#include "protocol/identity.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/text.hpp>

namespace services::identity::directory {
// Public user and group views contain no password or private store data.
// Each result owns the validated name, independent of the IPC completion.
struct Key {
    Lookup op;
    u32 id{};
    const char *name{};
};

struct Entry {
    u32 id{}, gid{};
    char name[name_size]{};
};

[[nodiscard]] inline Result<Message> query(const Message &call) {
    const auto port = service(Slot::identity);
    if (!port)
        return std::unexpected(Status::denied);
    const auto result = request(port, call);
    if (result.status != Status::ok)
        return std::unexpected(result.status);
    return result.message;
}

constexpr bool valid_id(u64 id) {
    return id && id < anonymous;
}

[[nodiscard]] inline Result<Entry> lookup(const Key &key) {
    auto call = services::message(key.op);
    const bool named = key.op == Lookup::user_name || key.op == Lookup::group_name;
    if (named) {
        if (!key.name)
            return std::unexpected(Status::invalid);
        if (!valid_name(key.name))
            return std::unexpected(Status::missing);
        call.length = length(key.name);
        memcpy(call.text, key.name, call.length);
    } else {
        call.args[0] = key.id;
    }
    const auto reply = query(call);
    if (!reply)
        return std::unexpected(reply.error());
    const bool user =
        key.op == Lookup::user_id || key.op == Lookup::user_name || key.op == Lookup::user_at;
    if (!reply->length || reply->length >= name_size || !valid_id(reply->args[0]) ||
        (user && !valid_id(reply->args[1])))
        return std::unexpected(Status::bad_image);
    Entry row{u32(reply->args[0]), u32(reply->args[1])};
    memcpy(row.name, reply->text, reply->length);
    if (!valid_name(row.name) || length(row.name) != reply->length ||
        (named && !equal(key.name, row.name)) ||
        ((key.op == Lookup::user_id || key.op == Lookup::group_id) && key.id != row.id))
        return std::unexpected(Status::bad_image);
    return row;
}
} // namespace services::identity::directory
