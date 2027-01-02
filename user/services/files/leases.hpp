#pragma once
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace services::fs {
using namespace xc;

// One listener. A positive live() also arms the coalesced last-close hint.
struct Leases {
    void *context{};
    Status bind(abi::ReplyToken token, Handle handle, u64 key);
    Result<bool> live(u64 key);
};
} // namespace services::fs
