#pragma once
#include "credentials.hpp"
#include "terminal.hpp"

namespace services::identity {
// Public lookup replies contain only names and numeric IDs. A member
// page carries whole NUL-terminated names and a versioned continuation.
enum class Lookup : u32 {
    user_id = 0x4900,
    user_name,
    user_at,
    group_id,
    group_name,
    group_at,
    members
};

// Only the trusted console receives the control badge. Names are inline.
// Authentication and password changes borrow a separate, read-only page.
// Enroll and login carry a private, unbound console lease in args[1].
enum class Op : u32 {
    state = 0x4a00,
    enroll,
    login,
    logout,
    password,
    add_user,
    add_group,
    join,
    disable
};

// Enroll and add_user can commit durably before home creation or
// installation fails. A nonzero reply args[0] holds the positive error
// code of this second step. Only a later login may retry activation.
inline constexpr usize password_min = 15;
inline constexpr usize password_max = sizeof(HiddenLine::bytes);

struct Proof {
    HiddenLine current, replacement, confirmation;

    void clear() {
        current.clear();
        replacement.clear();
        confirmation.clear();
    }
};

static_assert(sizeof(Proof) <= page_size && 2 * name_size <= abi::max_text);
} // namespace services::identity
