#pragma once
#include "console.hpp"
#include "credentials.hpp"

namespace services::identity {
// Stream complete fields. The terminal message size does not cap group count.
inline Status reserve_field(TextWriter &text, usize bytes) {
    if (text.remaining() >= bytes)
        return Status::ok;
    const auto rc = print(text);
    text.clear();
    return rc;
}

inline Status show_account(const Sessions &sessions) {
    const auto actor = sessions.current();
    if (!actor) {
        if (actor.error() == Status::denied || actor.error() == Status::unavailable)
            return println("no active session");
        return actor.error();
    }
    Text<abi::max_text> text;
    format_to(text, "{} uid={} gid={} groups={}", actor->name, actor->uid, actor->gid, actor->gid);
    for (usize i = 0; i < actor->count; ++i) {
        if (const auto rc = reserve_field(text, sizeof(",4294967295") - 1); rc != Status::ok)
            return rc;
        text.append(',').decimal(actor->groups[i]);
    }
    if (actor->administrator) {
        constexpr char label[] = " administrator";
        if (const auto rc = reserve_field(text, sizeof(label) - 1); rc != Status::ok)
            return rc;
        text.append(label);
    }
    return println(text);
}
} // namespace services::identity
