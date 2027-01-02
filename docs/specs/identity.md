# Local accounts and sessions

The [first boot guide](../guide.md#set-up-a-local-account) shows the
serial prompts. A system disk starts without a default account. The
operator at the first console can enroll the initial administrator.
Protect physical and host access during setup. A diskless development
boot has an anonymous temporary tree and no persistent accounts.

## Operator commands

| Command | Effect |
| --- | --- |
| `accounts` | Check enrollment and the shared retry delay. |
| `enroll USER` | Create the first administrator and attempt to activate that session. |
| `login USER`, `logout` | Start a fresh session or revoke the current one. |
| `passwd` | Check the current password before saving a replacement. |
| `useradd USER [admin]` | Create a user, a primary group and a private home. |
| `groupadd GROUP`, `join USER GROUP` | Create a group or add supplementary membership. |
| `disable USER` | Disable login and revoke the account's active sessions. The last enabled administrator is protected. |
| `id`, `whoami`, `groups` | Ask the [native programs](coreutils.md) to display the active credentials. |

`useradd`, `groupadd`, `join` and `disable` require an administrator. Names are case
sensitive and occupy 1 to 31 bytes. Start with an ASCII letter or
underscore. Subsequent characters may also include digits, dots and
hyphens. Enter passwords only at hidden prompts. The serial interface
accepts 15 to 128 printable ASCII bytes, including spaces. It rejects
overlong input and supports cancellation. No secret belongs in a
command, a boot image or a transcript.

## Authentication and durability

The trusted console and [serial service](services.md) collect secret
input in a short-lived mapping. The issuer receives a bounded proof
and clears temporary storage after use. The [password implementation](../../user/services/identity/password.cpp)
uses the pinned Monocypher Argon2id implementation with a 16-byte salt
and a 32-byte verifier. The current scheme uses 19 MiB, two passes and
one lane. Salt generation tries RDSEED and RDRAND where available and
rejects the change if neither supplies enough bytes. The [decision](../adrs/0024-local-sessions.md)
records the parameters and threat model.

One issuer serializes account changes and verification. Failed checks
for disabled accounts, unknown names and incorrect passwords return
the same public denial. A failed check delays the next attempt for
one second, doubling up to 32 seconds. The monotonic deadline and
failure count survive issuer replacement for this boot. Password work
stays off the file I/O path.

Only an explicit enrollment marker in `/etc/accounts` permits initial
setup. Missing or damaged records, an inaccessible store or a dirty
volume cannot trigger re-enrollment. The [database](../../user/services/identity/accounts.cpp)
has a versioned binary representation and an integrity digest. The
host image is trusted. A digest alone cannot protect against malicious
offline replacement or rollback.

The [writer](../../user/services/identity/store.cpp) stages a complete
private snapshot at `/etc/accounts.new`. The ext2 owner checkpoints
before and after replacing `/etc/accounts`. An uncertain update retires
the writer. The replacement loads the published snapshot. A lost reply
can follow a successful commit. Check `accounts`, `id` and the affected
state before trying another operation. Account creation and session
activation are separate. A saved user can log in again to finish
provisioning the home directory. The volume has [no journal](ext2.md#open-files-and-recovery).

## Who holds authority

The kernel tracks a [protected subject](subjects.md). The account
service owns its meaning. Only the issuer can install a newly reserved
revision on a consenting request. It first publishes the account name,
UID, primary GID, sorted supplementary groups and administrator flag.
A console lease binds the session to the current shell. A replacement
issuer checks the live lease again. Logout or loss of the console
revokes the revision, including for descendants. A later login receives
a new revision. Edits to group membership take effect on the next login.

Init retains a 1 MiB per-boot [projection](../../user/protocol/sessions.hpp)
with demand-allocated backing. The issuer appends immutable records
and can mark them inactive. Readers hold read-only mappings. Revoked
bytes remain valid for in-flight readers until reboot. Exhaustion denies
new publications. This budget does not set the account database size.
The current machine supports one interactive console. Concurrent login
terminals and saved-ID transitions remain [future work](../plans/users-and-shell.md).

A child inherits a subject and the grants selected for its role.
An administrator's ordinary program cannot issue credentials, change
accounts, read the terminal or manage hardware. UID zero has no
implicit kernel authority. The first user has UID and GID 1 and owns
the public root. The system reserves the private directories and
mount anchors. Only the identity service receives the account storage
badge. Ordinary programs can use the public account and group lookups.

## File access

The file owner resolves the subject captured at IPC admission and
checks its active revision for a named request. It selects exactly one
[permission class](../../user/services/files/permissions.hpp) in owner,
group, other order. Directory search applies at every step. Creation
and removal require write and search on the parent. Rename checks both
parents. Sticky removal requires ownership of the directory or target.
A set-group directory passes its group to new children and its set-group
bit to new directories. Mode changes require ownership. Set-group
requires membership and is supported on directories only.

The calling runtime applies the creation mask to new objects. A new
private home has mode `0700`. Administrative status does not override
file modes. Revocation closes future admissions that require a session.
An operation already admitted can finish. An existing [open lease](descriptors.md)
retains its own rights until release, including after unlink. Public
archive inspection and volume health are available before login.

## Verification

Run `xmake test account-contracts/accounts session-contracts/sessions`
for the account engine and publication contract. The KVM suites
`system/root` and `system/identity` use fresh random credentials on
private media and cover interruption, logout, issuer replacement,
access after revocation, two users over successive logins and reboot.
See [the acceptance record](../plans/root-volume.md).
