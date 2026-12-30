# ADR-0005 — Separate address-space work from scheduling

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

[xCore](../specs/xcore.md) requires parallel execution and safe reclamation.
A CPU waiting for a lock with interrupts masked cannot process a revocation
interrupt from the owner. Waiting with the old root active can deadlock.

## Decision

A scheduled thread belongs to exactly one CPU, either in its registers or
in its private FIFO. The assignment pins the process until the owner
saves the old state and transfers or drops the slot. A local yield or
preemption can choose the next thread without acquiring shared state.
Siblings can keep their current root and I/O map. A change to a device
lease forces all residents to reload that map.

Other CPUs post complete thread slots through a bitmap. A second bitmap
requests an owner check after a stop or an affinity change. Repeated
signals coalesce. Only the owner edits its FIFO. The idle transition and
the decision to notify a sleeping CPU share a lock. The sending CPU
accumulates a mask and sends interrupts after dropping the lock.
A busy CPU can donate one eligible thread at the next timer tick.

Each CPU owns a deadline tree. Remote cancellation clears a tag on the
waiting thread. The old owner ignores stale expirations. A new deadline
on that same CPU replaces the old slot. The BSP publishes the common
clock. No global ready queue or timer scan runs at each tick.

The shared scheduling lock still orders process state, placement, blocking
transitions, handle checks and IPC delivery. A per-process VM lock protects
address ranges, page-table edits and re-entry. A caller needing both takes
the VM lock first. The dispatcher can try a destination VM lock once. On
failure it releases scheduling state before waiting. No CPU waits for a VM
lock with its old root active.

A thread already owns its resident submission pages. Entering the kernel
to route a batch requires no VM lock. A CPU waiting for shared scheduling
state without the VM lock polls for translation revocation with interrupts
masked. It can leave the old root without either lock.

Before changing or retiring a translation, keep re-entry closed with the VM
lock. For a single replacement cached only on this CPU, update the leaf and
invalidate that page locally. Otherwise leave the root, notify all resident
peers, wait for their bits to clear, then edit the tree. Drop a frame reference
only after the old translation is retired.

## Alternatives

A single transition lock simplifies ordering but serializes unrelated page
faults. A central eligible-thread index still shared one cache line across
simultaneous yields. Locking individual page-table nodes would need a separate protocol
for range edits, COW and safe node reclamation.

## Consequences

Independent snapshots and faults can overlap. Threads editing the same
address space serialize. A lock holder cannot sleep. Keep CPU-state, stale
translation, wait cancellation and resource tests alongside the
[scaling benchmark](../benchmarks/README.md#parallel-snapshots).
