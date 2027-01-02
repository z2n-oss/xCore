#pragma once
#include "protocol/command.hpp"
#include <xc/objects.hpp>
#include <xc/memory.hpp>

namespace supervision {
using namespace services;

inline Result<RunPayload> decode_command(abi::Event &event, char (&copy)[RunPayload::capacity]) {
    auto &call = event.message;
    const auto bytes = call.args[3];
    if (bytes <= sizeof(call.text)) {
        if (event.memory || bytes != call.length)
            return std::unexpected(Status::invalid);
        return RunPayload::decode(call.text, bytes);
    }
    if (!event.memory || call.length || bytes > RunPayload::capacity)
        return std::unexpected(Status::invalid);
    auto view = Mapping::create(
        {.length = align_up(bytes), .memory = event.memory, .access = Access::read});
    if (!view)
        return std::unexpected(view.error());
    memcpy(copy, view->data<char>(), bytes);
    return RunPayload::decode(copy, bytes);
}
} // namespace supervision
