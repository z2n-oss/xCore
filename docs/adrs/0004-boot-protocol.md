# ADR-0004 — Separate boot adapters from the kernel with XCBP

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

[The primary platform](0001-boot-platform.md) uses UEFI. Kernel mechanisms
should work with other boot sources and avoid assumptions about firmware file
paths, structures and allocation types.

## Decision

Define the [xCore Boot Protocol](../specs/boot.md) with a versioned record
and architecture-specific entry state. The first adapter uses UEFI and a
configuration file. Test the adapter and the common record separately.

## Alternatives

Consuming firmware tables directly in the allocator would tie memory management
to UEFI. A Multiboot2 entry alone would require a different boot chain for the
first target. A future adapter can translate that protocol to XCBP.

## Consequences

Adapters must produce a normalized memory inventory and construct a common
address space. Incompatible changes require a new protocol major. The boot
protocol revision is independent of the project release version.
