# ADR-0016 — Separate handle lifetime, authority and revocation

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

[IPC](0006-async-rings.md) transfers attenuated memory grants.
[Device authority](0009-device-authority.md) separates reservation from
use. A numeric handle is meaningful only in its owner's table and
generation. A descriptor, an object reference and a permission grant
have different lifetimes.

## Decision

Define operations by ownership before exposing more syscalls. Copy
retains an independent reference with a subset of source rights. Move
consumes the source only at a successful transfer commit. Mint derives a
restricted authority with a permitted badge. Delegate defines further
delegation explicitly. Transfer names the transport and publication
point, including a private reservation before delivery. Close retires
one local name. Revoke requires authority over a specific lease or
binding and a protocol that makes its use stop. Closing a handle cannot
promise transitive recall of mappings or previously delivered grants.

Use the same rights checks, generation rules, publication and rollback
for individual and batched operations. An unread grant remains private.
Fork never exposes it. A failed operation releases every uncommitted
reservation. A delivered grant survives cancellation of the request.
Check the entire identity under the owner lock and release expensive
references after dropping it. Preserve consumed generations when
reclaiming sparse storage.

Keep application descriptors in user space. Consider process, thread or
address-space grants when a real operation needs a smaller authority
than the current construction or management rights. Specify the subject,
permitted verbs and effect of exit before growing the ABI.

## Alternatives

A global derivation tree would add shared writes and lifetime accounting
to transfers that need only an independent reference. A recycled table
index alone could name an unrelated object. Scanning all historical
slots on sparse operations ties their cost to unrelated past activity.

## Consequences

The [operation matrix and experiments](../plans/foundations.md#capability-review)
distinguish existing operations from proposals. Measure high-water
recovery, slot sparsity and contention before adding an index. Avoid
new global locks and benchmark-specific bank selection.
