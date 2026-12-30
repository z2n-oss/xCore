# ADR-0005 — Separate address-space work from scheduling

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

[xCore](../specs/xcore.md) requires parallel execution and safe reclamation.
A CPU waiting for a lock with interrupts masked cannot process a revocation
interrupt from the owner. Waiting with the old root active can deadlock.

## Decision

A scheduled thread belongs to exactly one CPU, either in its registers or
in its private FIFO, or in a published transfer to that CPU. The
assignment pins the process until the owner
saves the old state and transfers or drops the slot. A local yield or
preemption can choose the next thread without acquiring shared state.
Siblings can keep their current root and I/O map. A change to a device
lease forces all residents to reload that map.

Other CPUs post complete thread slots through a bitmap. A second bitmap
requests an owner check after a stop or an affinity change. Repeated
signals coalesce. Only the owner edits its FIFO. A sender publishes work
before atomically clearing the destination's idle bit. The owner atomically
sets the bit before a last drain. Both operations use acquire/release
ordering on the same word. Either the last drain observes the post or
the sender sees the bit and owes a wakeup. Unrelated bit operations
preserve this order. The sender notifies peers after releasing all claims.
A CPU without local work after a handoff can poll briefly before parking.
It holds no lock or user translation during the poll.
A busy CPU can donate one eligible thread at the next timer tick.

Each CPU owns a deadline tree. Publish the wait reason and timer owner
in a single atomic word. Only the owner can arm a deadline with its own
tag. Remote cancellation clears the tag. The owner drops stale leaves
after migration or slot reuse. A new deadline on the same CPU replaces
the old slot. The BSP publishes the common clock.

The owner can complete ordinary sleeps without a mailbox claim. An IPC
timeout takes the receiver's claim and checks ownership again in case
a reply arrived first. Consume at most eight deadlines per admission.
Changed affinity or a conflicting wait can take the ordered path.
[The timer experiment](../benchmarks/README.md#local-deadlines) compares
these policies under CPU load.

Keep the assignment bit on the thread. Once admission closes for a stop,
count outstanding assignments in the cancellation walk. Count an exiting
thread even if it has already saved its exit code but still owns a CPU.
Only the last departure can reclaim the process. A running process incurs
no write to a shared reference count on a block or wake.

Process lifetime, migration, handle changes and general delivery take an
exclusive scheduler ticket. The owner closes a gate and drains one active
flag per CPU before changing these objects. A CPU can participate locally
without contending on a shared reference count. Simultaneous admission
and closure use sequentially consistent stores and checks. An admitted
CPU clears its flag with release ordering after publishing its last change.
Participants cannot nest, block, allocate or wait for another participant.

A batch to one peer can claim the two processes with nonblocking attempts
under that gate. Each claim covers the mailbox, the list of receivers,
reply credits and blocked receivers. A local
exchange can transfer one assignment directly. A cross-CPU exchange posts
a complete slot to its owner, who can run it immediately. Order the saved
registers, credits and deadline removal before publication. If allowed
by affinity, a service can stay with its client when there is no backlog.
A failed attempt reuses the frozen ring
prefix for general delivery. Admission retries are bounded, service TLB
requests between attempts and eventually join the ordered queue.

A per-process VM lock protects
address ranges, page-table edits and re-entry. A caller needing both takes
the VM lock first. The dispatcher can try a destination VM lock once. On
failure it releases scheduling state before waiting. No CPU waits for a VM
lock with its old root active.

Changes to the handle table take the table lock inside scheduling state.
A read can instead take only the process's table lock. A map operation
takes its own reference there, then drops the lock before inserting the
mapping. Removal hides the slot before dropping the old reference. No
reader waits on scheduler state while holding the table lock.

A thread already owns its resident submission pages. Entering the kernel
to route a batch requires no VM lock. A CPU waiting for shared scheduling
state without the VM lock polls for translation revocation with interrupts
masked. It can leave the old root without either lock.

### Translation lifetime

The VM lock excludes new residents and serializes writers. A CPU records
its departure only after changing CR3. A writer updates the PTEs, publishes
one [command](../../kernel/tlb.hpp) with release ordering and sends an
interrupt to the other residents. When all the other CPUs are targets the
local APIC can notify them with one command. Each peer acquires the command,
invalidates its translations and clears its own bit with release ordering.
A peer can instead leave the root. A late interrupt consults the current
root and the current command. It carries no pointer into a retired tree.

Invalidate up to four pages individually on this target. Reload CR3 for
larger runs and when unlinking paging structures. See the
[range measurements](../benchmarks/README.md#translation-invalidation).
The writer overlaps the wait with interval updates. It can retire up to
64 consecutive leaves and six ancestors on the stack. Larger unmaps,
device lease changes and failed table construction drain residency first.
An unmap pins detached shared objects through wait cancellation so physical
addresses cannot be reused as unrelated wait keys.

A snapshot shares frames and clears write permission in both views, then
retires stale write permissions before returning. A concurrent writer that
misses in the TLB waits for the VM lock. A store through a still-writable
old translation precedes the last acknowledgment. A fault which replaces a
COW frame first removes the old translation, waits for readers, then makes
the new frame writable. The ordering prevents old readers from missing a
store to the new frame.

The current RAM-only runtime does not consume accessed or dirty bits.
Populate the accessed bit on present entries and the dirty bit on writable
leaves. Revisit this choice before implementing paging or writeback.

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
