// Linked only into the test issuer. Trap around the real store boundary.
// The client must resolve an interrupted request from authoritative state.
#include "services/identity/store.hpp"

namespace services::identity {
Status persist(const Accounts &) asm("__real_" XCORE_SAVE_SYMBOL);
Status intercept(const Accounts &) asm("__wrap_" XCORE_SAVE_SYMBOL);

Status intercept(const Accounts &accounts) {
    // The first group edit is interrupted before it can reach disk.
    if (accounts.group("pending"))
        __builtin_trap();
    const auto rc = persist(accounts);
    // Enrollment and the other group edit completed both checkpoints.
    if (rc == Status::ok)
        __builtin_trap();
    return rc;
}
} // namespace services::identity
