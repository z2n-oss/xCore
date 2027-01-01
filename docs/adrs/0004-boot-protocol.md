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

XCBP major 3 passes an immutable payload and the exact physical range
of the first executable within it. The adapter resolves the configured
name in its archive. The kernel checks containment and maps only a
[static root executable](../specs/boot.md#first-user-executable).
The payload owns the pages for the entire boot. Its format is an
agreement between the adapter and the first process.

Separate the low addresses required by the startup code from physical
memory managed after entry. XCBP carries a validated extent for
the sorted usable ranges. The UEFI adapter compacts its final descriptor
buffer in place, without retaining firmware types. Growing the direct
map can allocate page tables. Obtain a fresh map and key after any such
growth. Keep the low transition root until secondary CPUs have started.

## Alternatives

Passing a file name made the kernel responsible for locating programs
in a particular directory format. Copying the selected file to its own
allocation would consume additional pages and duplicate immutable data.

Consuming firmware tables directly in the allocator would tie memory management
to UEFI. A Multiboot2 entry alone would require a different boot chain for the
first target. A future adapter can translate that protocol to XCBP.

## Consequences

Adapters must produce a normalized memory inventory and construct a common
address space. Rebuild both firmware packages for XCBP v3. A v2 adapter
and v3 kernel cannot share a boot record. Incompatible changes require a
new protocol major. The boot protocol revision is independent of the
project release version.
