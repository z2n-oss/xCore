# Test and architecture review

This maintenance pass starts at `0a7a89f`. The implementation baseline,
kernel and user separation, C1, C2 and P0.1 through P0.5 have landed.
[P0.6](capacity.md) remains open. This review does not select a directory
or wake candidate or close any historical performance regression.

## Scope and order

1. Preserve project data on persistent storage and check the archive
   against the originals. Keep published evidence and unseen validation
   inputs separate.
2. Inventory the host contracts, guest programs, QEMU scenarios,
   benchmark checks and offline analysis tests. Trace the actual assertion
   or failure each protects. Remove obsolete, vacuous and repeated work.
   Keep different failure boundaries, concurrent schedules, cold and warm
   behavior, resource return, and independently measured workloads.
3. Trace production ownership and asynchronous progress from entry to
   completion, including failure and rollback. Check benchmark coupling
   and distinguish instruction or hardware constraints from policy.
   Preserve measured mechanisms unless a controlled comparison supports
   removal.
4. Check affected contracts on the host and with KVM, verify offline
   analysis and lint, then check temporary storage again. Keep evidence
   local and record any remaining risks and follow-up work.

## Host model boundaries

The current ownership test exercised both the old fixed frame map and
the active sparse bands. The repeated fixed-map loop and its unused
batch interface were removed. `frames-bench/frames` retains its reference
model, atomic interleavings, cache handoff and cross-arena checks.
`ownership/rollback` now checks empty and single-arena returns against
the active implementation alongside concurrent sparse and mixed returns.
Fixed-capacity frame and ready models moved from the kernel into
`bench/frames` and `bench/sched`. The guest dependency check now examines
kernel source files as well as headers and rejects runtime dependencies
on guest test programs. All three affected host checks passed, including
`scheduler-bench/scheduler`.

## Agent handoff

The local recovery supplement is
`artifacts/benchmarks/checkpoints/20270101T120323Z/tmp-recovery/`.
The archive and 5,008 source files compared equal. The manifest covers
1,835 CSVs. A content comparison found no second copy of 15 CSVs, one
trace and one stats file among working sources, docs, release products
and unsealed experiment directories. See the local README and
`matches.tsv` for the search boundaries. The data includes historical
inputs and trial builds. It has no bearing on which stages qualify for
the performance ledger. The earlier checkpoint is unchanged.
