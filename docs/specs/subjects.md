# Process and request subjects

[ADR-0021](../adrs/0021-credentials.md) separates credentials, object
authority and the caller's namespace. A subject is a boot-local reference
to an immutable credential revision. Zero means unassigned. A subject
never grants an operation, including when a future account record maps
it to UID zero. Only capabilities authorize the kernel operations below.

## Issuance and observation

The initial process starts unassigned. Its system grant can delegate
`issue_subject` separately from launch, management, power and devices.
The trusted manager may receive `launch_issuer` to start a leaf
with `issue_subject` alone. The manager cannot issue a credential with
its own grant. Its choice of issuer image belongs to the trust boundary.

An issuer reserves one fresh serial on its own grant, publishes the
immutable user-space record and then asks to install that exact revision.
A new reservation abandons the previous one. Neither abandonment, loss
of the issuer nor a failed installation makes a serial reusable.

The client consents to a single change on a specific request. The issuer
presents the live delivered token, expected revision and reserved serial.
Under both process gates the kernel checks the request snapshot, consent,
current revision and reservation before installing the subject for all
threads. Installing zero drops the identity under the same checks without
requiring a fresh serial. Success consumes consent and clears the pending
reservation. Failed checks change nothing. Neither a PID nor a supplied
number can select a process or assign a replacement.

A process can read its own current subject. A recipient can query the
admitted subject of a delivered request until its terminal outcome.
Admission captures one value under the same claims as every other part
of delivery. Waiting in a mailbox and changes to the process cannot
rewrite the snapshot. Wrong receiver, cancelled, replied or retired
requests supply no evidence. Process and thread reuse do not revive a
token. Account names, group vectors, transitions and their durable
records belong to the identity service. A missing or unavailable record
must deny discretionary access. No user database lookup runs in IPC.

## Session projection

The identity service owns the writer mapping. Consumers hold read-only
views. The [projection](../../user/protocol/sessions.hpp) stores sorted
64-byte records at the front and immutable supplementary group lists at
the back. A release store on the published count commits both together.
Holes in the reservation sequence carry no meaning. Lookups use binary
search on subjects and group membership. No password, verifier or disk
offset appears in the projection.

An owner can retire an admission atomically. Readers that already acquired
a view can finish without holding a lock or a pointer into another
process's heap. Retired bytes stay reserved until reboot. Exhaustion
fails a new login and never reassigns a subject. The serial login
backoff survives issuer replacement. The holder of a bound file lease
can finish using it after a mode change or revocation.

The local console owns one [lease](capabilities.md#service-leases) on
the identity port. Its key is the reserved subject revision. Only the
control reader holds the lease. Applications receive the subject through
delegated launch. Explicit logout revokes future admission before clearing
the kernel subject. Closing the console or losing its process triggers a
last-release hint. The issuer rechecks that key and revokes the stale
session. It also rechecks before announcing readiness after replacement.
A missing issuer delays this asynchronous cleanup until its next start.
A live console survives an issuer or manager restart.

This machine has one login terminal. Its watch and backoff live alongside
the public record count. Future independent terminals need one watch per
session. The current 1 MiB sparse boot allocation is a retention budget.
An application keeps its own identity and can finish authorized work after
logout. Reopening a path or querying a directory of accounts requires a
current admission.

The startup record has space for the identity endpoint and the public
projection in addition to the existing grants. This bound applies to
one inline launch. Each process has its own growable handle table.

## Launch and supervision

Ordinary launches and forks take the parent's subject under process
control at publication. An application launcher must hold both launch
and `launch_for`. The caller marks the run request for one launch.
The launcher places its delivered reply token in `Launch::on_behalf`.
After constructing the private image, the kernel verifies the token,
receiver, caller lifetime and unchanged revision at the commit point.
A failure before publication leaves the delegation usable. A success
consumes it without terminating the caller's reply credit.

The manager uses this path for foreground jobs and background applications.
Service startup remains an ordinary launch. Foreground state retains the
full shell PID, subject and job number together. Replacement can join a
live job and deliver an existing result. The new manager cannot replay
a dead token, infer a subject from a badge or relaunch during adoption.

## Representation and lifetime

A subject occupies one 64-bit word on the process. Only successful
reservation increments the shared serial. An IPC credit keeps the 62-bit
revision and two bits of consent in one word. A transaction carries
no group array. The existing submission word carries consent without
enlarging the ring. The origin thread generation and monotonic submission
position identify the request. With 16 credits, four bits select the
slot and 60 hold the position. Exhaustion returns a limit error.
A detached reply, an exited issuer and a reused slot cannot change the
snapshot. The 64-byte kernel credit still holds the queue links.

## Boundaries and checks

The [identity plan](../plans/users-and-shell.md) keeps the account
database, login, mode checks, complete authority transitions and resource
accounting separate. Process replacement belongs to B2. It must preserve
the subject at commit and leave the old image intact on failure. This
slice implements no set-ID path and installs no default account.

Verify generation and terminal races with host rings, malformed inputs,
denial, issuance and rollback with an alternate XCBP root, and foreground
reconnection with manager replacement. Compare message and process
storage, ordinary IPC and an explicit provenance query under KVM.

See the [M1 measurements](../benchmarks/subjects.md) for storage,
ordinary IPC, explicit subject queries and remaining performance costs.
