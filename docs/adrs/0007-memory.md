# ADR-0007 — Resolve memory through address-space intervals

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

The [runtime contract](../specs/runtime.md) requires independent loading,
protection changes, sparse allocations and safe copying. A process may have
more than one CPU executing its instructions.

## Decision

Represent each process as ordered, non-overlapping, page-aligned intervals.
Record current and maximum access independently of hardware page-table flags.
An interval identifies private storage, a shared object and offset, an image
slice, or a reserved system mapping. Apply the same checks to kernel copies
and hardware faults. Split a range only after validating the complete
operation and reserving any extra interval records.

Private resident translations own frame references. A snapshot or process
fork retains each resident frame and write-protects both views. Nonresident
pages retain their initialization recipe. The first writer takes a copy if
another reference still exists. A shared object owns its pages separately
and allocates sparse chunks as needed. Subject to the
[SMP ordering rule](0005-smp-transitions.md), processors leave a root before
translation revocation, frame replacement or reclamation.

## Alternatives

Slot-derived addresses bound allocation size and couple the loader to thread
and object limits. Eager duplication needs memory proportional to every
resident page before a child can execute. A user pager would require additional
lifetime and dependency rules for the pager's own code, stack and queues.

## Consequences

Kernel and user writes have identical COW behavior. A wait on a private word
uses process and virtual address so a COW write preserves the wait. A wait on
an explicitly shared word follows the physical page. A cached lookup and a sorted inline
array handle the common case. More than 127 ranges promote the array to an
intrusive red-black tree with gap summaries. Neighbor links support local
edits. See the [measured alternatives](../benchmarks/README.md). Memory pressure can still fail a later page fault.
Reserve a fraction of RAM for system tasks. The pager wire records are
reserved for a later implementation.
