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

## K3. Protocol for a future XSAVE mode

1. During CPU admission, collect CPUID leaf 1 and leaf 0xD data before
   permitting a user transition. Require XSAVE, legacy x87 and SSE for
   this mode. Intersect user components across the allowed CPUs. Start
   with XCR0 bits 0 and 1. Consider bit 2 only with AVX on every CPU,
   matching YMM component offset and size, and test coverage of its
   upper halves. No supervisor or compacted components in this mode.
2. Program CR4.OSXSAVE and the same XCR0 with XSETBV on each admitted
   CPU. Validate the enabled size from leaf 0xD subleaf 0 and each
   component's extent against it. Publish the mode after a rendezvous.
   On disagreement complete a coordinated rollback to legacy state
   before starting any user. A CPU joining later must satisfy the
   published contract before receiving work.
3. Reserve a 64-byte aligned buffer of the agreed size per thread.
   Hold it with thread state until the last CPU releases the assignment.
   Allocate before publication, unwind failure and scrub before reuse.
   Use standard layout, a zeroed header and reserved fields, a clean
   legacy area including MXCSR and an initial XSTATE_BV of zero.
   Use the full negotiated mask for XRSTOR and XSAVE. Keep the area
   private to the kernel. A saved state image must never come from
   unchecked user bytes. See [Intel SDM volume 1, chapter 13](https://cdrdv2-public.intel.com/843827/253665-sdm-vol-1-dec-24.pdf#page=325)
   and the [XSAVE operation](https://intel.github.io/SDM/instruction/XSAVE.html).
4. Preserve live-return checks. Save before publishing a migration
   or fork snapshot and restore before running on another CPU. Copy
   only initialized state at fork. Continue to save user bases separately.
   Test unavailable features, deliberately different CPU capabilities,
   fresh-slot initialization, nested traps, repeated migrations and
   fork with per-component sentinels. Measure state bytes and switch
   costs against the [legacy controls](../benchmarks/coordination/thread.md).
   Evaluate XSAVEOPT separately only after the simple protocol works.

[The isolated SSE2 trial](../benchmarks/foundations/README.md#k2-the-price-of-a-vector-interval)
left the production state model unchanged.
