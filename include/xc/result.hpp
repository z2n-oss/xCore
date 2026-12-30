#pragma once
#include <xc/abi.hpp>
#include <expected>

namespace xc {
// C++ results never appear in syscall records or shared event pages. Use
// only the non-throwing observers available to freestanding implementations.
template <class T = void> using Result = std::expected<T, Status>;

[[nodiscard]] constexpr Result<u64> decode_value(i64 rc) noexcept {
    if (rc < 0)
        return std::unexpected(Status(rc));
    return u64(rc);
}
} // namespace xc
