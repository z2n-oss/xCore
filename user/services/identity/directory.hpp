#pragma once
#include "accounts.hpp"
#include <xc/text.hpp>
#include <xc/memory.hpp>

namespace services::identity {
// Directory lookups use only public records. Never serialize a row of
// the password database into a query reply.
inline Result<Message> lookup(const Accounts &db, const Message &call, u64 version) {
    const auto op = Lookup(call.op);
    const bool named = op == Lookup::user_name || op == Lookup::group_name;
    const auto id = call.args[0];
    if (id > UINT32_MAX ||
        (named && (id || !call.length || call.length >= name_size || !valid_name(call.text) ||
                   length(call.text) != call.length)) ||
        (!named && call.length))
        return std::unexpected(Status::invalid);
    Message reply{};
    const char *name{};
    const User *user{};
    const Group *group{};
    switch (op) {
    case Lookup::user_id:
        user = db.user(u32(id));
        break;
    case Lookup::user_name:
        user = db.user(call.text);
        break;
    case Lookup::user_at:
        user = db.user_at(id);
        break;
    case Lookup::group_id:
        group = db.group(u32(id));
        break;
    case Lookup::group_name:
        group = db.group(call.text);
        break;
    case Lookup::group_at:
        group = db.group_at(id);
        break;
    case Lookup::members: {
        auto cursor = call.args[1];
        if (call.args[2] != (cursor ? version : 0))
            return std::unexpected(Status::conflict);
        if (cursor >= db.user_count() || !db.group(u32(id)))
            return std::unexpected(Status::missing);
        // Bound a sparse scan as well as a densely packed reply.
        const auto end = min(db.user_count(), cursor + abi::max_text);
        for (; cursor < end; ++cursor) {
            const auto &row = *db.user_at(cursor);
            if (row.gid == id || !db.member(row.uid, u32(id)))
                continue;
            const auto bytes = length(row.name) + 1;
            if (reply.length + bytes > sizeof(reply.text))
                break;
            memcpy(reply.text + reply.length, row.name, bytes);
            reply.length += bytes;
        }
        reply.args[0] = cursor == db.user_count() ? 0 : cursor;
        reply.args[1] = version;
        return reply;
    }
    default:
        return std::unexpected(Status::unsupported);
    }
    if (user) {
        reply.args[0] = user->uid;
        reply.args[1] = user->gid;
        name = user->name;
    } else if (group) {
        reply.args[0] = group->gid;
        name = group->name;
    } else {
        return std::unexpected(Status::missing);
    }
    reply.length = length(name);
    memcpy(reply.text, name, reply.length);
    return reply;
}
} // namespace services::identity
