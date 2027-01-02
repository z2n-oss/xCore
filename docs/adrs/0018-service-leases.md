# ADR-0018 — Anchor service leases to a stable capability

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

An open tmpfs file must survive deletion or replacement of its name.
Reusing that name must create a different file. A client may die before
reply delivery or without running any cleanup. A server may restart
while references remain in other processes. The service needs a way to
recover the set of live objects without tracking client exits, trusting
a process number or sending business messages through init.

## Decision

Keep descriptors, open descriptions, access modes, file identities and
directory policy in user space. Add a service-neutral form of ownership
to the [capability model](0016-capability-lifetime.md).

1. The client reserves a private handle for a port it can send to. An
   empty handle holds only the port. Include the handle in the request.
2. The listener presents a delivered, live reply token and that handle.
   The kernel checks the request owner, handle generation and exact
   listener. A nonzero service key binds an empty handle once. A query
   returns the existing key. The protocol never accepts a bare key as
   proof. Replay after completion or cancellation cannot bind a handle.
3. The stable port indexes live keys, with one count for all bound
   handles including inherited references. Duplicate descriptors share
   one user-space open description. The final close of that description
   closes its handle. The same kernel drop runs on exit and rollback.
4. The listener queries a key to decide whether to retain detached
   storage. A positive answer also watches its final release. Make
   checking and arming one operation. The final drop removes the key and
   posts a coalescible hint after releasing owner and index locks. A
   replacement scans detached objects and arms its own watches after
   readiness. Late notifications only cause another check.
5. Preserve the detached identity across service and manager recovery.
   Delete its contents only once no authorized open remains. Keep the
   namespace update recoverable independently from delivery of a reply.
   Never replay an interrupted mutating operation blindly.

## Alternatives

Explicit close messages cannot cover sudden death. A manager exit feed
adds a second source of client identity and races with transfers. A
kernel file object would duplicate the service's authority and policy.
A notification per descriptor would require an unbounded backlog or a
fallback reconciliation pass.

## Consequences

Each active key has one entry under its port. An ordinary IPC request
needs no lease operation. Reconciliation work belongs to the listener.
Protect gate lifetimes across concurrent close, reply and unbind. No
permanent client table, system-wide lease lock or allocation is needed
for a final drop. Check the [runtime stages](../plans/libc.md) under
host sanitizers and KVM, including termination before normal close.
