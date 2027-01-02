#pragma once
#include "accounts.hpp"

namespace services::identity::store {
// The private grant is confined to fixed account names and home creation.
Status load(Accounts &accounts);
Status save(const Accounts &accounts);
Status home(const User &user);
} // namespace services::identity::store
