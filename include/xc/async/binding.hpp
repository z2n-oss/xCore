#pragma once

namespace xc::async::detail {
struct Context;
inline constinit thread_local Context *active{};
} // namespace xc::async::detail
