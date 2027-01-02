#pragma once
#include <xc/result.hpp>

namespace services::identity {
using namespace xc;

inline constexpr usize password_min = 15;
inline constexpr usize password_max = 128;

void wipe(void *data, usize bytes) noexcept;
bool valid_password(Bytes secret) noexcept;

namespace detail {
// Private storage format. Accounts never returns this in a user view.
struct Verifier {
    u32 scheme, blocks, passes, lanes;
    u8 salt[16], tag[32];

    bool valid() const;
    Status assign(Bytes secret);
    Status verify(Bytes secret) const;
};
} // namespace detail
} // namespace services::identity
