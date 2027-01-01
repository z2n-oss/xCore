# ADR-0003 — Keep tmpfs data alive for one boot

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

The [xCore baseline](../specs/xcore.md) has only tmpfs. The file service may
fail while other processes remain active. A successful write should survive
replacing that process during the same boot.

## Decision

The [initial task](0012-root-recovery.md) allocates a sparse memory object
before starting the manager and retains its capability until reboot.
Allocation failure must leave the recovery console available. The
manager gives each new file service instance a mapping
capability. Only the file service interprets directory and file records.
The boot archive provides read-only files. The backing image holds a
metadata page and two payload pages for each of the 64 slots. The initial
format touches only the metadata page and publishes its signature last.

One writer publishes a complete record in one aligned 64-bit store before
replying. Stage a replacement in the other bank. Append into the invisible
suffix and publish its new length. A live entry keeps its name and parent.
Clearing the record removes the entry. An interrupted write may already
be visible if the service dies between publication and acknowledgement.

Before announcing readiness, check the mapping extent, signature, names,
parents and reachability. Rebuild the vacancy and child masks locally.
Retry only a clearly interrupted initial format. Reject a damaged image
without reformatting it. The request adapter copies a borrowed view into
the reply before another mutation.

## Alternatives

Keeping the only copy in the server's private memory would lose acknowledged
writes on a process fault. A disk-backed journal would change tmpfs semantics
and require a storage stack outside this delivery.

Copying an entire 4 KiB file on each append also permits atomic publication
but reads and writes the old prefix unnecessarily. An in-place overwrite
could expose torn data after a service fault.

## Consequences

The service must be able to reattach without relying on its old virtual
addresses. Restarting xCore discards the backing store. This protects against
service termination, with no guarantee against arbitrary corruption by a
writer that holds the memory capability.
