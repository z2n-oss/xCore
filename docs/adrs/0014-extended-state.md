# ADR-0014 — Keep the kernel integer-only and own extended state explicitly

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

The [scheduler](0005-smp-transitions.md) can return through a trap
without touching live user floating-point state. Its same-thread return
depends on both identity and the CPU that last saved the registers. A
compiler emitting a single vector instruction in an unexpected helper
can invalidate that contract.

## Decision

Keep `-mgeneral-regs-only` on ordinary kernel C++ including memory
routines. Audit actual instructions as well as compiler flags. Treat
FS.base as an opaque thread pointer. The user runtime owns the TCB.
Preserve user GS when FSGSBASE is enabled. Do not enable a new register
class in XCR0 until the entire save, restore, fork, first-entry, migration
and reclamation protocol covers it.

A future extended-state mode requires compatible capabilities, component
sizes and offsets on every CPU that can run a thread. Choose a common
mask before admitting users. Allocate correctly aligned per-thread
storage and initialize clean state. Preserve the existing fallback when
the chosen mode is unavailable. An XSAVE header must describe initialized
components and use the matching format at XRSTOR. Treat optional AVX as
a distinct feature decision. Never infer it from a compiler target alone.

Isolate any experiment with kernel vectors in its own compilation unit.
Use a scoped interval with a pinned CPU, excluded reentry, no faults,
no scheduling and an explicit save and restore of every affected user
component. Bound the interval. Measure the cost including state transfers
and disruption of live return. Keep a scalar implementation for contexts
that cannot satisfy the contract. Require evidence from real operations
before shipping such an interval.

## Alternatives

Changing global compiler flags for a header, or relying on a leaf
routine to avoid particular registers by accident, invalidates the
state ownership proof. Eager register transfers on every syscall
sacrifice the established fast return. Unconditional XSAVE consumes
per-thread memory even when a feature cannot be used.

## Consequences

The [experiment plan](../plans/foundations.md#register-state-and-library-headers)
gates optional features independently. Probe affected libc++ headers
with the actual general-register-only flags. Keep incompatible declarations
out of the kernel without shadowing the standard library or impersonating
another target.
