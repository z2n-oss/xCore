# ADR-0024 — Verify local passwords and issue protected sessions

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

The [credential protocol](0021-credentials.md) provides request
provenance and inheritance. A serial session now needs real authentication,
durable local accounts and groups, discretionary permissions and a safe
way to recover after service failures. A user-supplied UID must never
select the identity used for a filesystem operation.

## Decision

Keep the account database on the ext2 system volume behind a private
service grant. A fresh image contains a single explicit enrollment
marker. Allow initial enrollment only on that marker. A missing, corrupt
or inaccessible database, an unavailable entropy source or a failed
commit cannot reset the machine to enrollment mode. Keep the private
record out of listings and out of the public credential projection.

Only the trusted console collects passwords. Disable echo for the whole
secret exchange, including errors and retries. Keep passwords out of
shell history, command arguments, persistent logs and ordinary request
messages. Pass a bounded, short-lived memory grant, wipe transient bytes,
throttle failed attempts, and give unknown and disabled accounts the
same public failure result. No built-in password, reusable test credential
or implicit guest login is provided.

Use the unmodified [Monocypher](https://monocypher.org/download/)
Argon2id implementation, a fresh 16-byte random salt per password and
a 32-byte verifier. The stored version selects the work factors. The
initial budget is 19 MiB, two passes and one lane per verification, the
[OWASP memory-constrained profile](https://cheatsheetseries.owasp.org/cheatsheets/Password_Storage_Cheat_Sheet.html).
Use a serialized verifier within the identity service. Keep this cost
out of ordinary I/O. Accept 15 to 128 printable ASCII bytes, including
spaces, without composition rules or silent truncation. This is the
initial serial interface. Do not claim full international password or
[NIST](https://pages.nist.gov/800-63-4/sp800-63b.html) compliance.

Issue a fresh immutable credential on successful authentication.
Bind the session to the protected process subject and the actual
admission of each request. Publish the corresponding public snapshot
before use. Derive the effective UID, primary GID and supplementary
groups from that snapshot. Reject missing records. Keep account
administration distinct from file access and independent of UID zero.
A privileged startup policy may launch the isolated issuer. Ordinary
programs receive neither issuance authority nor administrative badges.

A filesystem evaluates owner, group or other mode bits in that order
and checks directory search, parent changes, sticky deletion and
set-group inheritance. Apply the caller's creation mask when a new
object is created. Check both parents of a rename. Preserve existing
open descriptions under the lease contract. A session change does not
reassign running children or reveal another session's private directory.
Keep the recovery console available without granting an unauthenticated
caller write access to the protected system volume.

## Alternatives

A read-only account list cannot support password rotation or persistent
administration. Static default passwords and numeric login switches would
bypass authentication. Kernel-side authentication would expand the trusted
computing base and couple kernel replacement to account storage.

## Consequences

The trusted system image, startup policy, credential issuer, storage
owner and serial console form the local trust boundary. Offline access to
the host image remains privileged. Filesystem checksums can detect damage
but do not authenticate an image against a hostile host. Network login,
secret encryption at rest, advanced identity transitions and POSIX job
control have separate gates. See [the integration plan](../plans/root-volume.md).
