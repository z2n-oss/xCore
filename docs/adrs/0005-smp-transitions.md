# ADR-0005 — Separate address-space work from scheduling

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

[xCore](../specs/xcore.md) requires parallel execution and safe reclamation.
A CPU waiting for a lock with interrupts masked cannot process a revocation
interrupt from the owner. Waiting with the old root active can deadlock.

## Decision

Each CPU has an interrupt stack, TSS, timer and current thread. An executing
thread pins its process. A per-process VM lock protects mapping records,
page-table mutations and re-entry. A shared scheduling lock orders ready
queues, waits, process state and IPC delivery. Acquire VM before scheduling
state. The dispatcher pins the next thread and saves the outgoing register
state before releasing the scheduling lock. When already holding the source
VM lock, a sibling can keep the same root. For another process, a single
nonblocking attempt at its VM lock allows a direct root switch. On failure,
drop the active root and release scheduling state before waiting. Private
construction and teardown need no competing VM lock. Typed pools, shared
objects and the frame bitmap have their own locks.

A register-only query and an unchanged empty poll have no wait points. For a call that needs VM access, try
the lock once while the CPU is still using the caller's root. On contention,
switch to the supervisor root and clear the CPU's residency bit before waiting.
An uncontended operation can return through the live trap frame without a
root switch. An interrupt leaves the user root before entering the scheduler.

Before changing or retiring a translation, keep re-entry closed with the VM
lock. For a single replacement cached only on this CPU, update the leaf and
invalidate that page locally. Otherwise leave the root, notify all resident
peers, wait for their bits to clear, then edit the tree. Drop a frame reference
only after the old translation is retired.

Schedule the oldest eligible thread at each quantum. A nonblocking call can
continue on its current CPU. A waiter releases the CPU and stays indexed by
its wake source and optional deadline. A cross-CPU wake targets an eligible
idle CPU.

## Alternatives

A single transition lock simplifies ordering but serializes unrelated page
faults. Locking individual page-table nodes would need a separate protocol
for range edits, COW and safe node reclamation.

## Consequences

Independent snapshots and faults can overlap. Threads editing the same
address space serialize. A lock holder cannot sleep. Keep CPU-state, stale
translation, wait cancellation and resource tests alongside the
[scaling benchmark](../benchmarks/README.md#parallel-snapshots).
