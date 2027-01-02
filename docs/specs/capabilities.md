# Capability ownership and withdrawal

A handle names a slot in one process. The low word holds the index plus
one. The high word holds a nonzero generation. Bit 63 is private to a
queued grant. Lookup rejects that bit even when the caller correctly
predicts the slot and generation. Closing the final generation retires
the slot permanently. Consumed names must stay invalid after fork.

A capability owns a reference to its object. A mapping, a mailbox
reservation and a port binding each have their own lifetime. Closing a
handle relinquishes that reference. Use the object's withdrawal protocol
when an operation must stop. See [ADR-0016](../adrs/0016-capability-lifetime.md).

## What the caller may create

| Source | Operation and result |
| --- | --- |
| Initial task | Bootstrap installs the full system authority only in this task. |
| Root system handle | Launch may delegate a nonempty subset of launch, launch_for, manage, reserve and launch_issuer. Alternatively the root may delegate issue_subject alone. An empty launch field grants nothing. |
| Issuer launcher | With launch and launch_issuer the trusted manager can start a leaf with issue_subject alone. The launcher cannot issue and the leaf cannot delegate. |
| Shared memory | Launch and request attachments require transfer on the source and read in the requested subset. A recipient can pass the region on only if its copy includes transfer. Memory grants have no badge. |
| Named port | A holder of bind, send and transfer may issue a send handle with a chosen badge at launch. Only the initial task may pass all three rights together with badge zero. |
| Anonymous port | Only the creator receives. A forked child receives a send handle and cannot mint further grants. |
| Device | The root reserves a range, interrupt line or [isolated PCIe function](pci.md). It may delegate transfer alone. This permits the constructor to issue use alone to a driver while keeping direct hardware access out of the constructor. |

The [launch policy](../../user/supervisor/policy.hpp) chooses actual roles
within these ceilings. A receiver observes the badge from the sender's
port capability. A copied integer in the payload carries no authority.

## Transfer and failure boundaries

1. The sender freezes a submission prefix. The endpoint claim protects
   the target binding and mailbox. The batch path checks the source
   identities and rights under their banks and secures enough destination
   slots before retaining references. A failed preflight has no effects.
2. The ordered path performs the same checks one submission at a time.
   It can grow a table or process a prefix when the rest will fail.
   Success is per request. The batch is an optimization of that contract.
3. A mailbox holds the private destination handle until delivery. A
   release store publishes the generation before the receiver can consume
   the completion. Cancellation or disconnect before delivery retires the
   private handle. After delivery the recipient owns the copy. Cancellation
   then affects the reply obligation only. Exit of a receiving thread
   also closes grants in its unread request completions.
4. Launch builds a private draft. Failed construction releases installed
   grants and mappings. Before publication it rechecks the creator and
   launch authority and acquires the requested listener binding. Fork
   excludes system authorities, device owners and named listeners. It
   takes the handle snapshot under process control after VM cloning.
   A parent's private mailbox reservation consumes the name in the
   child without transferring the reference.

The current transport copies. A future move must define a single commit
point for source consumption and destination ownership, keep the source
valid on rejection and define who owns an undelivered transfer after
commit. A send followed by close has two separately visible operations.

## Withdrawal and concurrency

- A reader pins a slot with the bank lock, checks the full identity and
  retains a reference before dropping the lock for VM work. Existing
  mappings outlive handle close. External mappings require transfer and
  use the requested access as their maximum.
- Local mutation combines the bank lock with process admission.
  Exclusive process control drains participants before changing port
  membership. This lets a participant check the port bitmap while
  memory grants change in other slots. The bank's free-list hint is
  advisory. A contended batch may fall back without reserving anything.
- Readiness controls future routing. Disconnect withdraws publication,
  cancels outstanding work and unbinds. The binding and surviving send
  handles keep the port alive across supervisor replacement. The
  one-shot reply token belongs to the server instance.
- An I/O lease stays exclusive until resident CPUs have dropped the old
  permission bitmap. Interrupt withdrawal masks the line and clears
  pending delivery. Deferred work must match the gate, process identity
  and handle before delivery. The last device reference returns the
  reservation. See [device authority](../adrs/0009-device-authority.md).

## Service leases

A client calls `create_lease(port)` on a send grant. The returned slot
cannot send or access data by itself. The listener can bind it once with
`lease_key(token, handle, key)`, using a nonzero 64-bit key. Pass zero
to query a binding. Both forms require a delivered request for the
current server, the original sender's live handle and the same port.
The reply token still needs its own completion. Cancel and reply end
authorization to use it. Neither operation undoes an existing binding.

Under the sender and receiver gates, the service can add a group to
[its port's index](../../kernel/cap/leases.cpp). The bank protects
publication to an inspecting thread. A provisional slot owns a port
reference. A bound group needs only one port reference across all its
handles. Fork retains each group. No service key is a capability.
Grants at launch and in ordinary IPC cannot transfer leases.

The listener asks `leased(key)` before reclaiming a detached object.
A positive result arms a final-release event for that listener generation
under the same lock that protects group deletion. A negative result
permits reclamation if the service has stopped issuing new leases.
Close and process retirement detach the last reference under the port
lock. The retired entry holds its port through notification. Delivery
acquires the destination gate after releasing the sender and index.
An old listener's watch cannot notify its replacement. On startup
recheck all detached objects against the bound listener before using them. Repeat on the
coalesced `lease_expired` event. See [ADR-0018](../adrs/0018-service-leases.md).

## Credentials and authority

A [subject](subjects.md) identifies the user's credential revision at
admission. A request can explicitly permit one checked issuance or
one delegated launch. Neither the subject nor a copied number conveys
authority. Issuance requires a separate capability and the actual live
request. The kernel never interprets an account number or looks up a name.

## Current authority boundaries

Management is deliberately broad. A manager may notify a live PID and
stop any live process except the root. Replacement managers must adopt
already running services. Restricting the operation to direct children
would break adoption. Wait requires a direct child. Thread lookup binds
the TID to the caller's process. Construction publishes a finished
address space and exposes no handle to edit a live target's VM.

Current callers need no additional process, thread or address-space
handle. A debugger, delegated worker controller or external pager may
need a narrower object grant. Specify the target generation, permitted
operations and fate of outstanding requests on exit before adding one.
Future descriptor tables belong to the user runtime. They can hold
native handles and implement descriptor sharing and close policy there.

## Checks

The [host IPC suite](../../tests/host/ipc.cpp) exercises delegation
failure and non-transitivity, badge minting, every memory rights subset,
denied and mixed batches, cancellation on both sides of publication,
receiver exit, concurrent replacement, fork and generation exhaustion.
[Device contracts](../../tests/host/devices.cpp) cover reservation
rollback, conflicting use and delayed interrupts after replacement.
Guest service recovery exercises stable bindings and device turnover.
