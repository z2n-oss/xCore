# ADR-0019 — Compose resources through explicit authority and asynchronous I/O

- **Decided on** 2027-01-02
- **Supersedes** None

> Everything is an object. Access requires authority. Names provide discovery. I/O is composable and asynchronous.

## Context

The shell selects a filesystem port and submits paths. A server can
replace a file at the same path or disappear during a request. A raw
pathname, slot number or reply key cannot represent an open object.
Native C++ code also needs direct access to services without paying for
a descriptor table, errno conversion or POSIX blocking behavior.

## Decision

Use object composition. A resource has a responsible owner, an explicit
lifetime and a set of supported operations. Keep these concepts separate.

| Concept | Contract |
| --- | --- |
| Identity | The owning service distinguishes incarnations, including after reuse. Identity alone grants nothing. |
| Capability | A grant limits the subject, permitted operations and further delegation. Validate actual authority on each protected operation. |
| Handle | A generation-checked local reference names a grant in one process. Release it once. |
| Lease | Retain the underlying resource for the approved period. Define the last drop, owner death, revocation and recovery behavior. |
| Namespace | Resolve names relative to a delegated view. A binding selects an endpoint. It cannot mint ambient authority. |
| Protocol | A typed operation defines inputs, completion, errors, ordering, deadlines and the point after which cancellation cannot undo effects. |
| FD | A user-space descriptor carries local flags and refers to a shared open description. The description owns status flags, position and a reference to the underlying object. |

Use the [same request lifetime](0006-async-rings.md) for native files,
block I/O and future pipes and sockets. SQ/CQ carries requests and
completions. The owning event loop correlates each request with one
terminal outcome and retires the submitted resources. C++26 coroutine
adapters may lend caller storage only for that lifetime. Use the same
operation codecs and completion rules for an explicit submitter and a
synchronous adapter. Cancellation can end waiting for a reply while
a committed change remains observable. Never retry a mutation based
only on a timeout. Isolate any outstanding device access from storage
the caller can recycle.

Services implement the protocols. The microkernel protects memory,
assigns hardware, enforces capabilities, schedules work and transports
messages. Keep naming, mount policy and POSIX adaptation in user space.
Compose lookup with protocol-specific operations. Do not introduce a
universal resource base class, a global namespace lock or a process
through which every operation must pass.

## Alternatives

A central descriptor service serializes unrelated objects. A common
virtual interface forces unrelated protocols to model the same verbs.
A per-operation path lookup can silently redirect an existing reference
after rename. Mixing descriptor flags with the lease makes it impossible
to model two independent opens and two aliases correctly.

## Consequences

An application can have a different namespace or fewer capabilities
than the shell. A successful name lookup alone never permits access.
An open file keeps its identity across unlink, replacement and service
recovery under [ADR-0018](0018-service-leases.md). Duplicate descriptors
and fork share the open description, including atomic position changes.
Closing one alias leaves the other aliases usable. File storage is
reclaimed after the last reference and any committed operation complete.

Use [the resource plan](../plans/resources.md) to verify these properties.
Keep tests of native C++ and C source compatibility separate. Preserve
typed errors, zero-cost ownership and CPU-local execution on native paths.
