#pragma once
#include "discovery.hpp"
#include "protocol/manager.hpp"
#include <xc/events.hpp>
#include <xc/text.hpp>

namespace services::manager {
struct Task {
    Message row;

    const char *name() const { return row.text; }

    u64 next() const { return row.args[0]; }

    u32 pid() const { return row.args[1]; }

    u32 restarts() const { return row.args[2]; }

    bool application() const { return row.args[3]; }
};

struct Unit {
    Message row;

    const char *summary() const { return row.text; }

    u32 next() const { return row.op; }

    u32 pid() const { return row.args[0]; }

    u32 runs() const { return row.args[1]; }

    u32 restarts() const { return u32(row.args[2]); }

    u32 failures() const { return row.args[2] >> 32; }

    u32 kills() const { return row.args[3]; }
};

inline Result<Message> row(const Message &query) {
    auto response = request(service(Slot::manager), query);
    if (response.status != Status::ok)
        return std::unexpected(response.status);
    const auto &value = response.message;
    if (value.length >= sizeof(value.text) || value.text[value.length])
        return std::unexpected(Status::invalid);
    return value;
}

inline Result<Task> task(u64 cursor) {
    auto query = message(ManagerOp::list_tasks);
    query.args[0] = cursor;
    auto reply = row(query);
    if (!reply)
        return std::unexpected(reply.error());
    if (reply->length ? reply->args[0] <= cursor : reply->args[0] != 0)
        return std::unexpected(Status::invalid);
    return Task{*reply};
}

inline Result<Unit> unit(ManagerOp op, const char *name, u32 argument = 0) {
    auto query = message(op);
    if (!copy_string(query.text, sizeof(query.text), name))
        return std::unexpected(Status::too_large);
    query.args[0] = argument;
    auto reply = row(query);
    if (!reply)
        return std::unexpected(reply.error());
    if (!*name && reply->length && reply->op <= argument)
        return std::unexpected(Status::invalid);
    return Unit{*reply};
}

inline Status kill(u32 pid) {
    auto call = message(ManagerOp::kill);
    call.args[0] = pid;
    return request(service(Slot::manager), call).status;
}

inline Status shutdown() {
    return request(service(Slot::manager), message(ManagerOp::shutdown)).status;
}
} // namespace services::manager
