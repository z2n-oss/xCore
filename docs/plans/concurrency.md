# Coordination and concurrency experiments

## Objective

Continue directly after the [stabilization checkpoints](stabilization.md).
First replace the system-wide scheduling admission protocol. Then reduce
synchronous work and data movement at the boundaries between CPU, process,
endpoint, VM and service owners. Preserve the [behavioral specification](../specs/xcore.md).
The baseline ABI is private. When the shape of an object or operation
changes, migrate all consumers and tests together. Remove superseded paths.

## Method

Begin with an audit of each transfer and blocking point. For each candidate,
state what owns the data before and after the operation, when it becomes
visible, how the last reader leaves and who reclaims it. Distinguish a
measured delay from a possible cost inferred from the source. Prefer a
simple uncontended path, explicit handoff, bounded work per interrupt and
batching at ownership boundaries. Where a lock is still useful, document
its order and prove that a holder never waits for the caller it excludes.

Use the same release images and workload drivers on pinned KVM CPUs.
Separate instrumentation from normal throughput and latency. Compare
2, 4 and 8 vCPUs using paired boots in opposite orders. Check p50, p95
and p99 per operation or batch, throughput, failed claims, wait cycles
and held cycles. Include a lightly loaded service, saturating traffic,
many independent destinations and one shared destination. Record the
affected controls and rejected candidates as well as gains. Recheck any
repeatable losses against boot variation and code layout. Use KVM for
all development runs and reuse results for byte-identical builds with
unchanged inputs. Keep the tracked CSVs, command lines and summary
sufficient to inspect a decision without the chat.

## Performance acceptance

Apply [the simplicity decision](../adrs/0011-simplicity.md) and the
[held-out validation and deletion review](../benchmarks/baselines.md#independent-validation-and-deletion)
to every remaining step, including the thread context and coroutine
plans. Identify a simpler control and freeze the acceptance workloads
before adopting a new mechanism. Finish each step with an explicit
review of the production call graph, ownership boundaries and code
that can be removed. Keep a generally effective optimization when
removing it causes measurable harm. Trace repeatable losses to data
ownership, movement or algorithmic work and verify the explanation
before changing policy. Carry verified gains and open losses forward.

Keep a [baseline ledger](../benchmarks/baselines.md) across stages. Record
the source, binaries, test inputs and host placement before changing the
next mechanism. Compare against the previous checkpoint and the strongest
reproducible earlier result for each workload, CPU count and metric.
Preserve negative results. Never merge best throughput and best latency
from different runs into a fictitious system. Reuse unchanged inputs.

When a loss recurs in paired runs, isolate the first changed component,
identify the added work and try a smaller implementation. Measure again
against both controls. Keep a regression open until the fix has been
verified or an explicit trade-off has been justified with a measured
benefit, its cost and the alternatives tried. Keep timing and instrumented
builds separate. Document cases where different ABIs or workloads prevent
an exact comparison.

### U9 investigation before replacing the scheduler gate

1. Preserve the K6 and U9 volumes, the early C1 profile and the selected
   capability builds. Rebuild U9 in isolation and check the bytes.
2. Bisect the service loss through ABI-compatible checkpoints. Time both
   client lanes separately outside the hot loop. Compare kernel changes
   only with a matching archive. Vary one service or copy path at a time.
   Keep the original end-to-end client as the acceptance workload.
3. Retest on 2, 4 and 8 vCPUs. Include four-CPU cross and grant traffic,
   shared receivers, word wake and echo tails. Check the kernel and user
   code independently for redundant copying, extra branches and queue
   work. Avoid tuning around a specific pathname or benchmark.
4. Carry verified improvements through the remaining experiments. A new
   accepted checkpoint can advance only the metrics it actually improved.

## Steps

A step can take several commits. Give every candidate a separate build
identity and rollback point. A correctness failure stops that experiment.
Keep failure evidence and retest the repair before measuring again.

### Global coordination first

- [x] **C1. Audit and baseline.** Trace every exclusive ticket and read-side
  admission to the data it protects. Include remote posts, deferred IRQs,
  handle lookup, process creation, stop, migration, replies, address waits,
  faults and collection. Measure coordination separately from VM, route,
  handle and word locks. Identify hidden scans and cache lines that writers
  share despite independent targets.
- [x] **C2. Coordination candidates.** Compare the current gate with scoped
  admission, owner-directed posts and deferred retirement. Define a protocol
  for unpublishing an endpoint or task, rejecting new references, resolving
  in-flight work and reusing stable slots. Establish a single linearization
  point for each transition. Keep unrelated CPU-local work independent while
  a lifecycle operation waits. Exercise progress with a delayed owner and
  a concurrent teardown. Check the model with host threads and TSan.
- [x] **P0. Capacity and ownership.** Complete the [capacity plan](capacity.md)
  before C3. Keep the C2 controls and the outstanding fairness and mixed
  tail measurements. Rework the experiments below for growing registries.
- [ ] **C3. Task lifetime and scheduling.** Apply the selected design to
  control, local dispatch, migration, affinity changes, joins, child waits,
  exits and reclamation. Replace shared writes with CPU-owned accounting and
  coalesced notifications where profitable. Test stop racing final departure,
  queues and stale timer entries. Profile mixed scheduling, spawn and retire
  traffic beside IPC. Remove obsolete global coordination code.

### C1 inventory at 7cb7d8b

The single [task ticket](../../kernel/task/lock.hpp) serializes writers.
Each successful acquisition closes admission and scans all eight CPU
slots. [Local attempts](../../kernel/sched/admission.hpp) publish one
active bit, recheck closure and leave before retrying. Local table changes
queue for a bank before admission. This ordering keeps a waiting bank
user out of the drain. A failed try-claim cannot wait for a peer within
the domain. The current scheduler probe counts closure as time held.

| Operation | State covered by the drain | Other ownership |
| --- | --- | --- |
| [Scheduling](../../kernel/sched/scheduler.cpp) | Retirement, affinity, migrations, donation and slow dispatch. Idle publication currently assumes exclusion of senders. | Only the destination CPU edits its FIFO, timer tree and live context. A posted assignment pins its task. Sibling rotation and short polling bypass control. |
| [Thread and process life](../../kernel/task/process.cpp) | Slot visibility, membership, assignment counts, joins, parent links, exit reports and final release. | Image loading, stack allocation, fork copying, destruction and region returns drop the ticket around private work. Copy IDs before publication. Never republish a retired slot with live references. |
| [Handoff](../../kernel/sched/handoff.cpp) and [rings](../../kernel/ipc/ipc.cpp) | Ordinary exchanges try endpoint claims. The ordered path can touch any destination. Withdrawal needs both the sender reservation and target queue. | Freeze input once per CPU. Protect the source bank, mailbox and destination grant through publication. An unread grant stays private. A delivered grant survives sender cancellation. |
| [Capabilities](../../kernel/cap/objects.cpp) | Allocation summaries, port metadata, inheritance, ordered removal and per-CPU handle deltas. | A bank alone protects read-only pinning. Local memory creation and release join the domain. Avoid releasing the bank before copying a retiring resource. |
| [Words](../../kernel/sched/words.cpp) and [timeouts](../../kernel/sched/timer.cpp) | Ordered cancellation, stale timer lookup, sleep and remote wake. A shared key may name waiters in several processes. | The fast path claims a bucket or endpoint. Only the arming CPU edits its timer leaf. A cached address needs the same root and revision through the last load. |
| [Exceptions](../../kernel/sched/trap.cpp), [control](../../kernel/task/syscall.cpp) and [IRQ](../../kernel/device/devices.cpp) | Stop after rejected faults, slow traps, lease changes, interrupt publication, notification and supervisor controls. | VM before task ownership. Service translation requests with interrupts masked. A failed root try-lock must drop residency and task ownership before waiting. |
| Statistics and shutdown | Ring deltas, handle counts, process and thread counts, final profile snapshots. | A snapshot must avoid unsigned underflow across independent owners. CPU counters can be sampled separately. Shutdown takes the final ticket. |

Instrument successful closures, actual active slots encountered, rejected
attempts and elapsed TSC separately from ticket wait. Require the binary
reports to agree with ticket acquisitions and verify the ordinary kernel
against U9. Run one set of independent request pairs alone and another
beside a create, run, exit and join loop on disjoint CPUs. Report
per-lane overlap as well as RPC rate, join progress and batch percentiles.
Reject lost replies, mismatched identity, duplicate wakes and resource
drift. Use the exact same guest workload for C2.

### C2 candidates and gates

Before changing admission, isolate the two-CPU scheduling tails. Compare a
voluntary yield with no other ready work against ordinary slice processing.
Keep the order of remote posts and control checks. For a cached private
wake, test a negative check inside admission using the bucket claim and
the existing per-process waiter bitmap. A wake must never miss a waiter
that observed an old user value. Preserve bucket exclusion for shared
aliases, real waiters and concurrent registration. Measure each change
alone and together. Check obligatory handoffs, blocked wakeups, migration
and page revocation. Retain a branch only if it helps the target workload
without shifting a reproducible loss onto another path.

The first two-CPU trial improved yield latency and lost time on mandatory
shared handoffs. Isolate the poll return. While a CPU polls with interrupts
masked, the general-registers-only kernel preserves the outgoing FPU and
TLS registers. A full save remains mandatory before relinquishing the old
assignment. Compare reloading with reusing that live state only if the same
non-reused thread ID returns to the same uninterrupted poll, the current
root is still resident and its latest save was on this CPU. A different
thread, an intervening execution anywhere else, root eviction or a control
operation must use ordinary restoration. Check migration, FPU/TLS contents,
stop, slot reuse, real blocked wakes and unrelated IPC.

1. Measure the existing participant flag, a process mask in each CPU row
   and separate cache lines per process and CPU. Model intersecting,
   disjoint and discovered peers. Delay one participant deliberately.
   Require unrelated work to complete and conflicted fallback to remain
   ordered. Record per-lane progress, rejection, closure and p99.
2. Compare the storage and publication cost with reusing the route claims
   for ordered operations. Keep the authority check separate from a
   speculative hint. A permanent directory may name a slot. It conveys no
   permission. Revalidate the full generation and binding under exclusion.
3. Move idle publication ahead of the final drain and make load sampling
   independent of global exclusion. Preserve all assignments until a
   CPU owner has saved registers and released the outgoing slot.
4. Introduce scoped exclusion for the lifetimes that can be separated.
   A slow path must name each protected object before access. Account for
   word buckets spanning processes, the endpoint on each end of a reply,
   and CPU-local deltas. Restore scope across private work only after
   revalidating the pinned owner. Measure interference and ordered fallback
   on the same boot archive before selecting the final protocol.

The [native thread context plan](thread-context.md) runs in parallel
with C2 and C3. Isolate FS writes and complete switch costs before
selecting an instruction policy. Change the CRT and thread storage
independently before C7, then validate heap and executor lifetimes
over the selected TCB in C7 and C8.

### C3 order of experiments

#### Implementation sequence on the growing directories

The release control is `3815470`. Retain the [capacity measurements](../benchmarks/coordination/capacity/README.md#separating-slot-order-from-image-layout)
and the separate validation workload. The removal criterion is progress
on disjoint processes while an owner is delayed. A common lock for all
control operations, a full CPU scan, or a global epoch on the ordinary
path would still violate it.

1. **Observations.** Each non-preemptible CPU publishes its own counts.
   Read removals before additions across CPUs. A busy sample can include
   newly created objects, with exact balances once operations finish.
   Shutdown can read the immutable prefix of the trace and the CPU-local
   counters. No sampling operation needs to close a process.
2. **Leaf ownership.** Make directory reservation independent from binding
   and publication. Serialize only the necessary extension work. Give
   device leases and port references independent lifetimes. Keep the
   mutable control list at the receiving CPU. A change post pins an
   assignment until the destination has withdrawn the post. Pop the post
   before entering process control. Validate cancellation and repost.
3. **Control transactions.** Resolve stable gates without borrowing a
   payload. Acquire only the caller and the affected gates, then reread
   publication and identity before any effect. A conflict releases the
   partial set before waiting. A second collision requires canonical
   FIFO reservation to bound retries. Keep batches bounded by the submission
   ring. Split unbounded teardown into withdrawals with revalidation.
   Compare reader admission with direct process ownership. Interrupts
   stay masked. Waits continue to service address-space revocation.
4. **Lifetime.** A private draft owns rollback. Retire the public binding
   before recycling a payload. A live assignment, queue link, supervisor
   event and parent observation each need an explicit release point.
   The last departure owns VM cleanup. Do not take a VM lock under a
   process claim. Do not wait for an owner under a word bucket, timer
   heap, device or control list lock. Service a cross-owner wake after
   dropping the leaf lock and checking the selected entry again.
5. **Cutover and deletion.** Remove the global ticket, closure list and
   all-owner path together with tests whose only contract was their
   presence. Retain independent progress, opposing claims, stale
   generation, fault recovery, migration and exact resource checks.
   Run sanitizers, lint, KVM system tests, paired performance and lock
   profiles against the control, then independent validation. Explain
   remaining limits and remove superseded protocols.

1. Distinguish the cost of reserving an unpublished slot from the cost
   of publishing a runnable thread. Compare a registry-only first ticket,
   staging the mappings before taking a single publication ticket, and
   per-process publication. An unpublished draft owns rollback. A thread
   ID and its ring must become visible together. Reuse is legal only after
   the previous CPU has released the slot. Avoid introducing a new lock
   that duplicates the scheduler's registry protection.
2. For a self-directed affinity change, distinguish a query, a request
   that keeps the current CPU and a migration. The current CPU alone can
   relinquish live registers. Save before posting. Preserve notification,
   lifetime and pressure accounting when a change or a stop races the post.
3. Trace join registration, termination, abandoned calls, the last thread
   and the last departure separately. Check whether the existing VM
   guard and process participant can cover ordinary joins. A retiring
   thread can owe deliveries to other processes. Complete all withdrawals
   and unlink wakes under their proper scopes. Keep cleanup and TLB waits
   out of ordered control.
4. Measure local and remote creation, repeated migration, reclamation
   beside IPC and service tails separately. Require no leaked slots,
   mappings, handles or resident CPUs and compare against the C2 build
   before changing the CRT in T3 and T4.

#### Writer retirement criteria

The [kernel review](../kernel-review.md) identifies two different costs
in the current kernel. A ticket serializes writers globally. Closing
a gate then scans CPU rows and waits only for affected participants.
A replacement must let independent writers progress even when one
participant or writer is delayed.

- Start with observations. Keep ordinary statistics off the all-owner
  path. Define per-field sampling guarantees. Preserve exact cross-CPU
  balances at a quiescent diagnostic checkpoint. Unsynchronized loads
  of the current plain counters would race. Sampling independent totals
  can also underflow when acceptance and completion occur on different CPUs.
- Only the CPU running a thread can hand off its live registers.
  Compare CPU-owned publication with short per-process critical sections
  for membership and join. Isolate registry growth from ordinary slot reuse.
  Stop new references, drain existing obligations, release the last CPU
  assignment and reclaim after the final reference. Preserve generation
  checks on every new binding.
- Replace each dependency on the single writer before removing the ticket.
  This includes control-list links, the closure list, the single blocking
  waiter assumption in [word buckets](../../kernel/sched/words.hpp), device
  leases and lifecycle records. Track residual uses through C4 and C6.
  Do not block under partial payload claims. When several writer queues
  remain busy, reserve tickets in increasing key order before draining
  any reader or touching a payload.
  Keep final shutdown coordination explicit.
- Delay one owner while unrelated processes create, join, deliver and
  retire. Check independent progress and bound retry work. Compare
  cache-line writes, remote atomic operations, scans, IPIs, spin time,
  memory use and worst-client tails. Measure same-core handoff, cores
  sharing a cache and more distant cores where available. Derive placement
  from discovered hardware. Keep test topology out of production policy.

#### Publication and reclamation trials

The [first screen](../benchmarks/coordination/lifetime.md) isolates
mapping, join and migration. Pair early and late slot acquisition with
the direct join. Separate a worker with a registered joiner and an
empty CQ from one that owes replies or withdrawals. Hold the VM lock,
the process participant and the endpoint claim while observing the
queue and publishing exit. After publication an affinity update cannot
write the header. The assigned CPU pins the owner even across stop.
Unmap without a task ticket. Only then publish the result, detach
membership and recycle.

Compare ordered slot reservation in the growing registry with atomic
reservation before publication. A private slot has no published owner
and a retiring assignment must finish before another CPU can initialize
its storage. A directory lookup that gains a binding after the first
scope calculation must revalidate coverage before reading payload.
Check stale timers, stale replies, process stop, full tables, partial
mapping failure and simultaneous creation on separate CPUs. Keep the
registry simpler if these changes do not improve the paired results.

For migration compare immediate park with the normal bounded poll.
Measure the cost of rewriting a still-scheduled phase and releasing
and reacquiring assignment. Keep full register capture on the source
before posting the slot. Release admission before polling and keep
the ordinary final drain on every idle path.

### C4 experiments on endpoint ownership

1. Start from the selected C2 and C3 builds. Preserve the complete binary
   message, including bytes beyond the text length. Isolate time spent
   holding a remote claim after publishing to a peer with no waiter.
   A pending wake still pins the peer until the assignment transfers.
2. Compare the current active list with an index in the target mailbox.
   Keep queued requests FIFO. A disconnection must still complete each
   origin's unread requests in submission order even after credit reuse.
   Account for object layout, writes to unrelated origins and teardown.
3. Measure multiple receivers and clients independently. Compare sharing
   delivery logic between ordered and local routes with owner-driven
   drains. A committed prefix cannot be replayed. Each rejected reply
   consumes a local credit, each accepted reply publishes exactly once
   and cancellation races must leave no outstanding grants.
4. Retest both busy and quiet service traffic. Separate the cost of
   polling from the work it saves. Prioritize releasing claims, avoiding
   redundant accesses and eliminating shared writes over prediction.

### Kernel follow-through

- [ ] **C4. Endpoint and IPC.** Establish explicit ownership of listener
  publication, queue cells, reply credits and attachments. Compare current
  paired claims with independent receiver admission, single-owner drains
  and batched handoff. Cover many clients, multiple receivers, queued
  grants, revoked tokens and simultaneous shutdown. Inspect repeated
  message copies, zeroing, scans and fixed polling. Compare adaptive
  polling with fixed and disabled controls for local and remote peers.
- [ ] **C5. VM and reclamation.** Audit pressure, pool contention, shared
  object publication, page-table mutation, COW and the last-reference
  path. Compare bounded per-owner caches and batch retirement. Only reuse
  translations and frames after the last relevant acknowledgement or
  departure. Quantify TLB target count, flush granularity, IPI volume,
  waiting time, memory footprint and idle cost. Test return to the
  baseline after peak pressure, failed allocation, concurrent unmap and
  address-space destruction.
- [ ] **C6. IRQ and clock.** Separate interrupt acknowledgement and
  delivery from unrelated scheduling work. Test revocation and masked
  pending events during driver restart. Separate monotonic time reading,
  deadline precision and preemption policy. Compare periodic timing with
  higher-resolution reads and per-CPU event programming. Validate CPU
  migration, time wrap, missed deadlines, idle wake frequency, early
  completion and actual wake latency against an independent reference.
  Keep a tested fallback for the emulated CPU.

### User space and end-to-end review

- [ ] **C7. User audit and heap.** Inventory process-wide locks, blocking
  calls, implicit ownership, scans, redundant copies and repeated ring
  entries. Compare contention under same-thread and cross-thread frees,
  affinity changes, bursts, fragmentation and idle reuse. Check fork
  with active siblings, error unwinding, TLS teardown and page return.
- [ ] **C8. Runtime and service concurrency.** Build a [native C++26
  coroutine runtime](coroutines.md) over the existing per-thread rings.
  Migrate selected clients, foreground control and service continuations.
  Preserve explicit business state and the direct batch API.
  Compare bounded in-flight
  requests and worker or owner models for serial, tmpfs and supervision.
  Remove avoidable synchronous round trips. Group reads and writes without
  changing file publication or error semantics. Check responsiveness of
  the recovery console, deadlines, late replies, interrupts and retained
  storage during failures. Measure service throughput and tail latency.
- [ ] **C9. Combined review.** Run sustained mixes of CPU work, short-lived
  tasks, memory edits, grants and real service traffic. Inject service
  failures while clients make progress. Verify no leaked frames, slots,
  grants, outstanding calls or abandoned replies. Compare representative
  workloads with both the stabilized baseline and the preceding best
  candidate. Re-read the final ownership graph, remove redundant variants,
  run relevant lint, sanitizer and KVM checks and record residual trade-offs.

## Verification for coding agents

- C3 control checkpoint. The per-process FIFO, local reader and endpoint
  code passed 169 clang-tidy inputs, all standalone headers, 24 script
  tests, growth, rollback, KVM volume, SMP, requests, services, population
  and diagnostic overlap. The [first 1,110 KVM boots](../benchmarks/coordination/ownership/README.md#removing-the-common-writer)
  are screening evidence. Follow up the remaining IPC and handle costs
  before selecting a kernel for independent validation.

- C3 ownership cutover. Removed the shared writer, CPU admission table,
  closure list and all-owner operations. [ADR-0005](../adrs/0005-smp-transitions.md#coordination)
  records ordered reservation, endpoint claims, local readers and release
  rules. The initial control pass processes only the published backlog
  and releases the outgoing VM before entering other processes. The
  bounded version passed registry, ownership, local and IPC contracts
  under ASan, UBSan, leak detection and TSan. KVM volume, requests, SMP,
  services, population and the four-CPU lifetime profile passed. The
  subsequent FIFO change also passed the host contracts. Independent
  KVM validation remains sealed until selection.

- Word queues support multiple blocking callers. Shared wakes keep at
  most a caller and one other gate on the control path, release the
  bucket before switching claims and check the current head again.
  A count under the bucket bounds both deliveries and handoffs despite
  new arrivals. Host alias, changed-head and queued-writer tests, KVM
  SMP, requests, population and a contention profile passed.

- [Directory ownership](../benchmarks/coordination/ownership/README.md)
  uses a word per group. The directory lock protects growth and changes
  to the extension list. Concurrent writers and readers, reuse, growth
  rollback, TSan, ASan, UBSan, leak checks, the host growth test, KVM
  population, SMP and a lifetime lock profile passed. In that profile
  the directory lock was taken twice. The task writer still serialized
  access in this intermediate kernel.

- Device reservations use leaf locks for the one I/O APIC and port
  number space. Interrupts revalidate a stable gate, PID and handle.
  Port bindings and references survive concurrent handover. The IPC
  contract includes simultaneous claim and release on two CPUs. KVM
  services, SMP, requests, population and a mixed lock profile passed.

- C3 control links. A per-CPU leaf lock protects only the coalesced
  change list. The owner drops it before processing an assignment.
  Host checks removed their outer control mutex and now repost links
  during reuse. They passed, as did KVM SMP, 9 and 65 CPU affinity
  and a lifetime profile with distinct control counters.

- C3 observations. The aggregate statistics call and shutdown no longer
  close all processes. Live balances count additions and removals at
  the issuing CPU. A host stress check samples between 50,000 additions
  and matching remote debits. Local and IPC contracts, KVM SMP, requests,
  services, population and a four-CPU lifetime lock profile passed.
  P0.6 artifact verification covered 343 ledger entries.

| Check | Result |
| --- | --- |
| Entry | The [stabilization log](stabilization.md#verification) records the starting architecture. C1 starts from the integrated user and kernel checkpoint. |
| C1 | Recorded the entry inventory. The quiescence model passed. Ordinary kernel loadable bytes match U9. Verified 30 [KVM boots](../benchmarks/coordination/README.md) and 130 files in `artifacts/benchmarks/concurrency/c1.sha256`. Eight-CPU lifecycle interference spent 9.92 million TSC ticks closing admission out of 12.88 million held. The control saw only four occupied slots. |
| C2 identities | Published listener destinations and thread owners are independent of changing task payloads. Draft reservations roll back before slot reuse. The IPC model, two-CPU KVM service recovery and eight-CPU KVM SMP passed 3/3. The model covers a second bind, withdrawal, rebinding and thread slot reuse. |
| C2 models | All 336 [host lanes](../benchmarks/coordination/layouts.csv) completed their in-window work. Both scoped layouts avoided refusal on disjoint pairs. Delayed-reader, extension, reuse and bounded fallback checks passed 2,048 rounds per lane and layout in release, TSan and ASan with UBSan and leak detection. The host model has no VM or IRQ work. |
| U9 isolation | The rebuilt U9 release matched all three archived artifacts. [44 diagnostic boots](../benchmarks/regressions/README.md) separated the service and kernel costs. The tmpfs change alone restores its own lane. The earlier Echo loss remains a separate comparison. |
| U9 tmpfs | The [isolated result and name changes](../benchmarks/regressions/README.md#reconstructing-each-reply) restored the tmpfs lane on both diagnostic topologies. The publication contract passed in release and ASan with UBSan and leak checks. It now covers long-to-short reuse and the full empty success reply. |
| U9 queue publication | Eliminating temporary submissions and completions helped separately and together. Direct publication retained the private kernel copy of submissions. The IPC model passed in release, TSan and ASan with UBSan and leak checks, including repeated request to reply reuse of every slot. |
| U9 recovery | [372 KVM boots](../benchmarks/regressions/README.md) across eight series isolated the losses and verified the combined fix. The original service pair beats K6 and U9 in 12/12 pairs. Mainline passed 3 host contracts, all 6 KVM system scenarios, ASan with UBSan and leak checks, IPC TSan and lint on 151 entries. The production archive matches the restored U9 programs plus C1 interference. |
| Performance ledger | Verified 21 [stage and reference captures](../benchmarks/history/stages.csv) against archived volume and driver digests, with 1,725 per-metric results. The historical mapping preserves another 77 source selectors. Two host script tests cover partial and duplicate boots, pairing and metric direction. [72 mainline KVM boots](../benchmarks/coordination/recovery/interference.csv) pair C1 and the recovered branch. |
| C2 placement and T1 | The [idle handshake](../benchmarks/coordination/README.md#idle-notifications-and-cpu-ownership) works without global exclusion. Per-owner counters, separate parking flags and a read-only check on busy targets passed local contracts, TSan, ASan, UBSan, leak checks and KVM system tests. [Thread trials](thread-context.md) narrow live register reuse to word waits. Lint passed 152 entries before the final return-record change. Verified the 16-byte continuation in the SMP check and 120 paired boots. |
| T2 | [Hardware selection](../benchmarks/coordination/thread.md#selected-cpu-policy) passed the eight-CPU enabled and two-CPU masked KVM checks, including user changes across preemption, migration and fork. Verified 144 boots and 602 archived files. Direct access cut dispatch p99 by 13–14%. Mandatory shared wakes require a separate placement trial. |
| TLS placement | [Preserving TLS alignment](thread-context.md) fixes a page displacement in a real PIE. The ELF contract passed in release and both sanitizer configurations. KVM loader and eight-CPU SMP passed with an over-aligned TLS object. Lint passed 152 entries including T1 and T2. |
| T2 wake placement | [Three follow-up series](../benchmarks/coordination/thread.md#who-writes-a-sleeping-threads-result) cover 564 boots. Keep the success return local and shared wait state in one cache line. The T1 archive comparison reduced mandatory relay p99 on all three topologies. Validated 7,110 ledger entries with volume and driver hashes. With aligned ELF placement, the IPC model, local scheduler, KVM requests, eight-CPU SMP and two-CPU masked SMP all passed. |
| C2 ownership sets | [Admission](../../kernel/task/owners.hpp) can extend a CPU row or a writer's process set. The first integration explicitly uses all processes. Eight-CPU KVM SMP and the IPC and quiescence contracts passed, including TSan, ASan, UBSan and leak checks. The quiescence release binary matches the tested candidate. Four parser tests cover 56- and 64-byte records. The new parser verified 102 older boots, preserving all 168 drain rows with zero extensions. |
| C2 process coverage | [1,392 KVM boots](../benchmarks/coordination/scopes.md) separate full and scoped exclusion, placement, destination discovery and bucket claims. Integrated IPC, CPU-local dispatch, SMP, request, service, volume and embedded EFI checks passed. The host IPC and local tests passed TSan and ASan with UBSan and leak checks. Standalone compilation covered 109 headers. Six script tests and lint on 152 entries passed. The new schedule exercises a stale hint while the predicted process stays closed and a control post between local replacement and selection. |
| C3 measurements | [Parallel lifetimes and affinity](../benchmarks/coordination/lifetime.md) passed eight preliminary KVM boots on two and eight CPUs. The integrated archive and both drivers match the checked bytes. Eight parser tests include incomplete runs, bad percentiles and mismatched totals. |
| C2 and C3 trials | [The wider IPC check](../benchmarks/coordination/scopes.md#full-workload-check-before-selection) rejected the outstanding-call hint after a 36% fan-in loss at four CPUs. [267 KVM boots](../benchmarks/coordination/lifetime.md) covered competing creators, migration, switch cost and ticket counts. A bounded poll repaired the two-CPU migration tail and reduced the eight-CPU interval by 77.6% against ordered control. Eight-CPU KVM SMP passed for the three poll candidates, combined mapping and join, quiet exit and striped slot reservation. |
| Architectural review rule | [ADR-0011](../adrs/0011-simplicity.md) applies to all remaining stages. The local copy, full-ring and backlog branches have been removed from the working implementation. Their measurements remain available. The only callers of the scheduler's conditional acquisition are two host allocation assertions. |
| C2 deletion review | [288 KVM boots](../benchmarks/coordination/scopes.md#writer-queue-decision) compared three queue layouts after removing two test-only methods. The new blocking writer saves 1,072 text bytes in this build. Host allocation assertions now use the wait callback. IPC, local, quiescence, SMP and request checks passed. IPC and quiescence passed TSan and ASan with UBSan and leak checks. Ten script tests passed. Archived 240 ring-pressure and 165 reclamation boots. Keep the four-CPU interference tail open. |
| C2 IPC review | [540 KVM boots](../benchmarks/coordination/simplification.md) isolated speculative destination state, conflicting retry budgets, idle polling, credit checks and fixed-size copies. Immediate parking cut independent throughput by 45% at eight CPUs. Fixed message moves slowed Echo with tmpfs in every pair. Keep both rejected variants out of production. |
| C2 verification and C4 preparation | [702 KVM boots](../benchmarks/coordination/simplification.md#rejecting-invalid-input-once) isolated the freeze boundary and copy implementation. Four-CPU pair throughput and service tails need follow-up. An [injected supervisor delay](../verification.md#fork-and-supervisor-progress) reproduced transient process slot pressure on both kernels. The revised guest passed both delayed runs, the normal volume test and six runs alongside four spinners. A prior 64-run spinner job hit the outer 180-second deadline after 38 complete runs. |
| C2 independent validation | [900 screening boots](../benchmarks/coordination/simplification.md#work-on-each-attempt), 480 confirmation boots and [225 independent boots](../benchmarks/coordination/acceptance.md) exposed a repeatable mixed-destination loss. A further 168 boots separate writer fallback and endpoint contention. Keep the candidate open. Both guest drivers passed the warmed snapshot check on the revised reporting code. The 154-file lint pass, isolated compilation of 110 headers, 16 script tests and the historical artifact check passed. |
| C2 group claims and runnable peers | [1,923 KVM boots](../benchmarks/coordination/acceptance.md#order-of-endpoint-acquisition) separate claim order, rotation and ordinary workload costs. Preserve single-destination publication. An extra CPU-local flag reduced switches but lost four-CPU mixed p99 in every pair. Keep the burst fairness issue visible for C3 and C6. |
| C2 | The [independent workload](../benchmarks/coordination/acceptance.md#decision-and-remaining-costs) passed 315 KVM boots and offline replay. The C2 release kernel matches the selected bytes. Eight integrated checks, 17 script tests, 110 standalone headers, 154 lint entries and 30,969 historical metric rows passed. IPC, scheduling and quiescence passed TSan, ASan, UBSan and leak checks. Keep per-lane fairness and mixed p99 open. |

## Agent handoff

P0 capacity work precedes C3 and all further small-scale tuning. Preserve the C2 controls. Remove process and thread cardinality from admission, identity, IPC, lifecycle and user management before extending retirement experiments.
