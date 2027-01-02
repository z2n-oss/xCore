# ADR-0021 — Inherit protected credentials and delegate authority separately

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

A generation-bearing process ID selects a task for supervision. Port
badges describe a particular grant. Neither can describe a person, an
authenticated session or the supplementary groups that a filesystem needs.
An application can supply arbitrary identifiers, names and message bytes.
A manager can outlive a login or restart during a launch.

## Decision

Separate three questions for every user-visible operation.

| Question | Owner | Evidence |
| --- | --- | --- |
| Who is acting? | Identity service and protected process state | An issued credential and its generation |
| What may this subject do here? | Capability holder and resource service | Rights on the actual object plus applicable service policy |
| Where is the name looked up? | Session namespace | A granted root, working directory and mount bindings |

The kernel protects an opaque, immutable credential reference and the
authority to install it. The identity service owns the account and group
database, real, effective and saved UID and GID, supplementary groups and
session policy. Each credential revision denotes one immutable snapshot.
Reserve an explicit unassigned state for bootstrap and failed resolution.
A missing identity grants no discretionary access. UID zero has no special
kernel powers. Keep process management, authentication, device access and
identity issuance as separate grants.

Ordinary creation and fork inherit the parent's snapshot. A delegated
launcher needs an explicit, scoped transfer of the requesting subject for
a launch on its behalf. It cannot borrow the manager's identity. Bind a
request to the identity at admission. A listener can query its provenance
through the original delivered request. A recycled PID, a later credential
switch or a user-provided badge cannot change that evidence. Keep
unrelated local IPC free of account lookups. Avoid copying groups on
every message. Preserve identity across manager and identity-service
replacement or return an explicit unavailable result.

Credential changes commit once for the whole process. Validate the old
revision, the requested transition and all authority reductions before
publishing a replacement. Keep outstanding operations attached to their
original context. Give a new login a fresh set of mounts, working directory,
device and service grants, descriptor table, budget and environment. Carry
only documented capabilities across an identity boundary. Privileged
execution from a file requires a separate decision. Leave set-ID elevation
disabled until its trust chain and revocation rules are verified.

At lookup and open, require both an appropriate service grant and the
filesystem's traversal and mode checks. Once granted, an open description
continues to name the same object across rename, unlink and a later mode
change. Session teardown, explicit revocation and last close have different
effects. FAT32 lacks native Unix ownership metadata. Publish an explicit
mount owner, group and masks or keep it private. Reject unsupported changes
to metadata. Do not infer ownership from a path, file name or disk serial.

## Alternatives

Using UID as authority would let identity changes create privileges
outside the issuing service. A user database inside the kernel would
couple every account policy revision to the privileged code. Looking up
a mutable PID at receive time can attribute a queued request to a later
subject. Per-request identity RPC would make all services depend on one
server's availability.

## Consequences

The first implementation must prove provenance, checked inheritance,
atomic transitions and recovery under concurrent use. POSIX account APIs
project the same records. [Multi-user gates](../plans/users-and-shell.md)
separate this work from application bring-up.
