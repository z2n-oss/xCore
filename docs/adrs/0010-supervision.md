# ADR-0010 — Drive user services from a boot manifest and events

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

The first supervisor launched four programs in a fixed order, counted a PID
as proof of readiness and retried every exit immediately. A failed launch
could stop the supervisor. An administrator needed a way to manage services
and schedule short-lived work from the serial console.

## Decision

Keep a [manifest](../../boot/services.conf) in the boot package. Compile it
to versioned records with a host tool. Validate the records, graph and
image policy at packaging and in the [replaceable service manager](0012-root-recovery.md). Bind hardware,
privileged handles and control badges through a separate trusted
[policy](../../user/supervisor/policy.hpp).

Size service state from the [validated graph](../specs/services.md#compiled-service-graph).
Borrow definitions from the read-only archive. Build reverse edges and
missing-prerequisite counts once. A readiness change touches only direct
dependents. Traverse prerequisites iteratively when activating a job and
keep a tree of minimum deadlines in topological order. This preserves
the launch order while avoiding a sweep over idle units. Pending controls
link only active requests. Polling them costs work per outstanding
command and needs no allocation on the event loop.

Reserve a recovery path in the validated graph. Start serial independently
and allow the shell to depend only on serial. Keep the file service and echo
probe outside that path. Init keeps the sparse [tmpfs backing store](0003-tmpfs-lifetime.md)
alive independently of manager and file service lifetimes. The console
does not require a successful allocation.

One event loop drives a [state machine](../../user/supervisor/lifecycle.hpp)
using the next deadline, IPC and process exit events. Require explicit
readiness before publishing an endpoint. A one-shot job satisfies a dependency
only on successful exit. Periodic work runs with a delay from completion.
Use reverse dependency order at shutdown. Allow already running clients to
survive a disconnected service. See the [service contract](../specs/services.md).

The manager borrows a validated, immutable [catalog](../../user/supervisor/catalog.hpp).
The [child registry](../../user/supervisor/children.hpp) compares complete
PIDs and permits an exit event to arrive after reuse of a kernel slot.
It stores only live entries in an AVL tree, reserving each node before
launch. A process listing resumes at the strict successor of its last
PID. A failed allocation for a fork notification stops the untracked
child. An optional application quota leaves service launches independent.
[Control waits](../../user/supervisor/controls.hpp) own one pending token
per unit. Inspect only active waits. An exit of the shell discards its
tokens. A separate [foreground binding](../../user/supervisor/foreground.hpp)
names the shell, job and application. Keep the current reply token
private. A surviving shell can attach a fresh one to a recovered job.

Validate readiness for the exact starting instance. Reply directly, check
port publication and then commit the running state without another dispatch
in between. A revoked reply token or a failed publication leaves the
original startup deadline armed. This prevents dependents from observing
an instance as ready after an incomplete handshake.

## Alternatives

A C++ table would require relinking the supervisor for every timing change.
A text parser in the initial process would put parsing and diagnostics in
the most trusted user process. A dedicated thread per job would consume
stacks, kernel objects and wakeups even while the system was idle.

## Consequences

A single owner serializes policy decisions. Independent processes execute
concurrently. The kernel supports generic port publication and coalescing
notifications. An invalid manifest fails before executing its services.
An unavailable prerequisite leaves dependents waiting and exposes the reason
through the console. The initial task is trusted. Its failure stops
the system. The manager can be replaced during the same boot.
