# ADR-0003 — Keep tmpfs data alive for one boot

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

The [xCore baseline](../specs/xcore.md) has only tmpfs. The file service may
fail while other processes remain active. A successful write should survive
replacing that process during the same boot.

## Decision

The user supervisor retains a capability to the RAM backing store for the
duration of the boot. Pass a mapping capability to each instance of the file
service. Only that service interprets the directory and file layout. Publish
complete updates before replying to clients and use the image as the source
of read-only boot contents.

## Alternatives

Keeping the only copy in the server's private memory would lose acknowledged
writes on a process fault. A disk-backed journal would change tmpfs semantics
and require a storage stack outside this delivery.

## Consequences

The service must be able to reattach without relying on its old virtual
addresses. Restarting xCore discards the backing store. This protects against
service termination, with no guarantee against arbitrary corruption by a
writer that holds the memory capability.
