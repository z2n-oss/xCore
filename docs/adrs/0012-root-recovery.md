# ADR-0012 — Keep recovery resources independent of the service manager

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

The previous initial process both held irreplaceable capabilities and
implemented supervision policy. A fault in a control request, dependency
transition or program launch could take down the machine. The native
[loader](0008-linking.md) also makes it possible for a holder of a
delegated launch right to prepare a new address space directly.

## Decision

Keep the permanent trust boundary small. The initial process owns root
authority, stable service identities, resources that survive replacement
and recovery records. It starts and recovers the manager. It never loads
a requested application or interprets the service graph. Limit the
manager to the construction, binding and control rights it needs. Keep
the power and hardware roots private.

The manager owns the manifest, dependency ordering, readiness, restart
policy, rate windows, timers, jobs and operator requests. It constructs
service and application processes using a user library. An application
does not share the manager's lifetime. Clients talk to stable ports
directly. Manager replacement leaves other endpoints bound, devices
assigned and tmpfs pages live.

Distinguish irreversible facts such as a published PID or an exit from
the manager's decisions. Retain enough information to reconcile a crash
on either side of a launch, a ready handshake or an exit. Identify an
instance by its entire generation-bearing PID. Rebuild derived indexes
from committed state before running policy. Include one-shot completion,
manual stop, rate limits, periodic deadlines and shutdown in recovery.

A reply token belongs to one receiver lifetime. An interrupted control
call reports its interruption. Clients can inspect the resulting state.
The shell can reattach to its foreground invocation with the same
shell identity and job number. Preserve the exit result across a gap in
observation. Reattachment cannot launch a second copy of the command.

## Recovery protocol

Construct the manager with a non-transitive subset of system rights.
Keep the stable management port closed until reconciliation finishes.
The root records ordered kernel receipts in a [PID index](../../user/init/ledger.hpp).
A census identifies existing processes. A bounded delivery window
transports changes. Only an acknowledged prefix releases storage.
Coalescing a wakeup cannot overwrite a receipt. Ordinary lifecycle
events need no standing RPC.

The manager deposits the capability for a same-boot checkpoint.
Only the first page is mapped into init. Service rows, the foreground
result and the shutdown decision remain private to manager code.
[Revisioned copies](../../user/supervisor/history.hpp) protect a graph
transition across a restart. Rebuild derived state after identifying
committed processes. Repeat an incomplete publication or stop only
for the matching generation. The manager owns all application image
lookups. Init loads only the manager.

## Alternatives

Putting a launch broker or a second policy engine in the root adds a
round trip, parsing and duplicated trust to every launch. Recovering by
replaying autostart loses manual intent and can duplicate work. Making
reply tokens transferable across a crash enlarges the IPC contract and
does not solve ambiguous command side effects.

## Consequences

Root failure remains fatal. Manager recovery is a same-boot guarantee.
Unknown outcomes require a status query. The [integration plan](../plans/construction.md)
covers capability bounds, publication and recovery at each failure boundary.
