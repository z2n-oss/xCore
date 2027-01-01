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
- [x] **C3. Task lifetime and scheduling.** Apply the selected design to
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
control operations, an admission scan of all CPUs or a global epoch on
the ordinary path would still violate it.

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

#### Review and acceptance

The [pre-cutover review](../kernel-review.md) separates ticket contention
from waiting for readers. The [earlier lifetime study](../benchmarks/coordination/lifetime.md)
isolates mapping, join, migration and park costs. Keep those controls
alongside the [per-process study](../benchmarks/coordination/ownership/README.md).
Use [ADR-0005](../adrs/0005-smp-transitions.md#coordination) for the
current acquisition and retirement rules.

- Delay a writer while an unrelated process creates, joins and retires
  a thread. Check a complete request and reply independently. Distinguish
  scheduler progress from a short run in which a host CPU did not run.
- Keep a queued writer ahead of later attempts. A refused reader must
  not be able to advertise work indefinitely. Test disjoint owners,
  opposing reservations, a replaced binding and colliding reader lanes.
- Measure independent and shared destinations, sibling handles, unrelated
  joins, migration, service time and address wakes. Inspect per-owner
  contention, slowest completion and progress at first completion.
  Compare physical cores, shared hardware threads and uneven placement
  without making production decisions from host topology.
- Verify resource return at quiescent checkpoints. Preserve stale ID,
  late timer, cancellation, failed publication and last-departure checks.
  Incomplete work and missing overlap both invalidate timed samples.
  Retain the reason for every rejected run.

#### C3 tail follow-up

The four-CPU shared-service tail rose in both directory series. Report
per-client maxima and percentiles outside the timed section. Also split
Echo from tmpfs elapsed time. Repack an identical instrumented guest
for all kernels. The acceptance workload stays uninstrumented.

- A sender promotes its local pin after it holds the server. Try
  releasing the caller first so that a new arrival at the server cannot
  immediately collide with the departing caller. Measure refused claims.
- Test the scheduling hypothesis separately. On a new local wake, allow
  an already committed, still runnable caller to yield to the ready FIFO.
  Do this after all claims have gone. Check progress, extra switches and
  elapsed time, including independent channels and fan-in. A diagnostic
  limited to the direct transfer cannot become the general policy.
- Keep the registration rules independent of both experiments. A
  diagnostic can establish that a particular decision affects latency
  without justifying new production state or another IPC scheduler.
- Compare a common FIFO decision at syscall return to an IPC-only rule.
  The caller can yield only after committing the call. A blocked or
  switched thread never rotates a second time. Separately compare using
  the existing direct root transition for a rotation and a blocking wait.
  Include dispatch, register-only calls, shared wakeups and creation.

#### Affinity transfers on the selected directory

The first ordinary comparison confirms a four-CPU migration regression.
Measure placement before changing it. Transfer the existing assignment
under a CPU-local process pin when the calling thread changes its own
mask. Compare immediate parking with the existing empty-owner poll.
Use one mask validator and one publication operation for local and
remote changes. Preserve register saves, IRQ exclusion, current control
posts and the process stop barrier. The owner must not retain a borrowed
thread after posting it. Preserve a writer path for incoming changes,
foreign threads and whole-set copying from the user's address space.

Compare migration, timers, sibling lifecycle and unrelated IPC against
the [frozen C3 results](../benchmarks/coordination/ownership/README.md#ordinary-comparison).
Verify high CPU IDs and simultaneous remote affinity writes. Also keep
a mixed affinity workload out of selection, with staggered shared-memory
handoffs, CPU subsets and an independent distribution of target CPUs.

### Placement and wait indexes after C3

Follow the [placement and address wait plan](placement-and-waits.md)
before extending endpoint ownership. The [placement comparison](../benchmarks/coordination/placement/README.md#choosing-among-many-cpus)
keeps the per-CPU park handshake and one pressure scan. The
[address comparison](../benchmarks/coordination/waits/README.md)
selected an owner directory with one FIFO per key and no global
chains. Keep the old chains as a historical control. Include private
parallel tails, shared relays and mixed service traffic in C4.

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

- [x] **C4. Endpoint and IPC.** Establish explicit ownership of listener
  publication, queue cells, reply credits and attachments. Compare current
  paired claims with independent receiver admission, single-owner drains
  and batched handoff. Cover many clients, multiple receivers, queued
  grants, revoked tokens and simultaneous shutdown. Inspect repeated
  message copies, zeroing, scans and fixed polling. Compare adaptive
  polling with fixed and disabled controls for local and remote peers.
- [x] **C5. [VM and reclamation](../benchmarks/coordination/retirement/README.md).** Audit pressure, pool contention, shared
  object publication, page-table mutation, COW and the last-reference
  path. Compare bounded per-owner caches and batch retirement. Only reuse
  translations and frames after the last relevant acknowledgement or
  departure. Quantify TLB target count, flush granularity, IPI volume,
  waiting time, memory footprint and idle cost. Test return to the
  baseline after peak pressure, failed allocation, concurrent unmap and
  address-space destruction.
- [x] **C6. [IRQ and clock](../benchmarks/coordination/time/README.md).** Separate interrupt acknowledgement and
  delivery from unrelated scheduling work. Test revocation and masked
  pending events during driver restart. Separate monotonic time reading,
  deadline precision and preemption policy. Compare periodic timing with
  higher-resolution reads and per-CPU event programming. Validate CPU
  migration, time wrap, missed deadlines, idle wake frequency, early
  completion and actual wake latency against an independent reference.
  Keep a tested fallback for the emulated CPU.

### User space and end-to-end review

- [x] [Process construction and service recovery](construction.md) after T4.
  The user loader constructs all ordinary processes. Init retains stable
  resources and the manager can recover in place.

- [x] **C7. [User audit and heap](heap.md).** Inventory process-wide locks, blocking
  calls, implicit ownership, scans, redundant copies and repeated ring
  entries. Compare contention under same-thread and cross-thread frees,
  affinity changes, bursts, fragmentation and idle reuse. Check fork
  with active siblings, error unwinding, TLS teardown and page return.
  Begin with a single small-block lock and the current page-return policy.
  Separate the independent partial lists by size class. Verify homogeneous
  and mixed sizes plus ring transfers between allocating and freeing
  threads. Check pressure with no retained allocation and with long-lived
  objects. Reserve an independent size sequence, migration and fork while
  allocating for acceptance. Keep shared callbacks ahead of all heap locks.
  A per-thread list needs ownership that survives thread exit, cross-thread
  returns and fork. Count any retained pages and the cost of registration
  before committing to a cache.
- [x] **C8. Runtime and service concurrency.** Build a [native C++26
  coroutine runtime](coroutines.md) over the existing per-thread rings.
  Migrate selected clients, foreground control and service continuations.
  Preserve explicit business state and the direct batch API.
  Compare bounded in-flight
  requests and worker or owner models for serial, tmpfs and supervision.
  Remove avoidable synchronous round trips. Group reads and writes without
  changing file publication or error semantics. Check responsiveness of
  the recovery console, deadlines, late replies, interrupts and retained
  storage during failures. Measure service throughput and tail latency.
- [x] **C9. Combined review.** Run sustained mixes of CPU work, short-lived
  tasks, memory edits, grants and real service traffic. Inject service
  failures while clients make progress. Verify no leaked frames, slots,
  grants, outstanding calls or abandoned replies. Compare representative
  workloads with both the stabilized baseline and the preceding best
  candidate. Re-read the final ownership graph, remove redundant variants,
  run relevant lint, sanitizer and KVM checks and record residual trade-offs.

### C9 acceptance workload

Use a test-only application in an alternate archive. The regular shell
starts a CPU-bound process and a client at the same time. The client
edits a private mapping, verifies a COW snapshot and posts a read-only
grant to Echo together with a file request on a separate port. The host
uses files to require progress before and after a management outage,
a deliberate Echo outage and a file owner fault. Interleave normal
static and dynamic launches with an application failure. Require the
same background PIDs across manager replacement. Observe a real
disconnect and verify replies by full ticket and payload.

Check client-verified grants, private copies, continued preemption and the
client's bounded latency sample. Check object counts across replacement.
Compare free pages after repeating the cycle against the same owners.
Keep the helper out of distribution images. Use KVM on a small and a larger
guest, then run a finite comparison of unchanged normal workloads
against the previous stage and the historical ledger. Treat sustained
resource growth or lost progress as failures. Timing effects of the
fault sequence are observations, without a latency threshold.

## Verification for coding agents

- C9 review. The [integrated comparison](../benchmarks/coordination/integration/README.md#release-comparison)
  covers 286 KVM boots. The [diagnostics checks](../benchmarks/coordination/integration/diagnostics.md)
  cover the cold and warm launch costs. Debug volume, EFI and loader
  passed. Runtime traps passed volume, loader, mixed and SMP. Restoring
  release flags reproduced the measured kernel, archive and both
  deliverables. Host runtime and services passed ASan, UBSan and leak
  detection. Stop the comparison here. Keep two-CPU transfer rate,
  shared-receiver tails and historical service costs visible.

- C9 workload. [Nine mixed boots](../benchmarks/coordination/integration/README.md)
  passed with the normal kernel and test-only client. Nine additional
  diagnostic boots identify the placement effect on live slab counts.
  Deleted temporary instrumentation. Exact post-warm-up page, handle,
  process, thread, region and in-flight counts match.

- C8 service review. [Fifty KVM boots](../benchmarks/coordination/tasks/README.md#directory-and-console-work)
  cover file replies and two rejected alternatives. SMP, services and
  volume passed with the selected archive. Both file and serial contracts
  passed under xmake, ASan, UBSan and leak checks. Rebuilt the accepted
  archive byte for byte after removing both experimental paths.

- C8 task execution. [Comparison and rollout](../benchmarks/coordination/tasks/README.md)
  cover 328 executor boots, 54 channel and service boots and 20 cold
  starts. Rejected the longer ready batch after the placement check.
  Host jobs and tasks passed ASan, UBSan and leak checks. Tasks also
  passed TSan. Eight affected KVM tests passed. After sharing the client
  event handler, adoption, services, SMP and volume passed again. Checked
  148 standalone headers, 25 script tests and 185 lint inputs. The
  [service follow-up](coroutines.md#service-follow-up) then measured the file pipeline.

- C7. [Concurrent heap](../benchmarks/coordination/heap/README.md)
  complete. Six KVM scenarios passed. Rebuilt the freestanding runtime
  with undefined-behavior traps and passed SMP, volume, loader and
  adoption. Restoring the normal flags reproduced all three measured
  artifacts exactly. Lint covered 183 files, the standalone check covered
  143 headers and the 25 script tests passed. The 357-boot study includes
  the residual four-CPU remote p99 variation. Continue with C8.

- L1–L3 and R1–R3. The [construction checkpoint](construction.md)
  covers delegated authority, exact generations and manager replacement
  during an active job. The [launch study](../benchmarks/coordination/launch/README.md)
  records the terminal shutdown fix, serial echo batching, paired
  startup costs and independent mixed service measurements. No
  compatibility path remains. Continue with the C7 heap.

- T4. Combined worker storage and interval retirement passed memory
  ownership, SMP, volume, population and loader checks. The [paired study](../benchmarks/coordination/threads/README.md#worker-storage-and-reclamation)
  tracks the shift in join latency, the batch correction, the separate
  allocation control and outstanding IPC variation. Stop the T4 trials.

- C6 [timing](../benchmarks/coordination/time/README.md) passed
  162 selection boots, 24 precision and fallback boots and 36 independent
  boots. The volume, standalone EFI, service, request, SMP and population
  checks used the same kernel and archive. Local scheduling, IPC and
  service control passed ASan, UBSan, leak checks and TSan. The
  millisecond control budget stays wrap-safe. The 25 analysis tests,
  129 standalone headers and 172 lint entries passed. Track the residual mixed
  service and shared receiver costs in the runtime comparisons.

- C6 interrupt acknowledgement passed the IPC contract under ASan,
  UBSan, leak checks and TSan. [Live lease replacement](../benchmarks/coordination/time/README.md)
  and the requests, SMP and services tests used the same kernel.
  Follow with monotonic time and CPU-local alarms.

- C5 selected the [one-walk retirement](../benchmarks/coordination/retirement/README.md)
  after comparing detached counts, sender bookkeeping, frame grouping
  and sparse traversal. The final 180-boot series retains late-start
  rejections separately. Release volume, EFI, SMP, high memory, population
  and rollback passed with byte-identical selected artifacts. Ownership
  passed ASan, UBSan, leak checks and TSan on the final path. The same
  tools covered shootdown and IPC contracts. Lint analyzed 172 files
  before the last branch removal. Repeat with C6.

- [Endpoint selection](../benchmarks/coordination/endpoints/README.md)
  used 210 paired KVM boots with lock controls and 36 independent boots.
  Rechecked single-worker, grant, relay and wait losses with alternate
  layout and CPU placements. Preserve the two-CPU worker and eight-CPU
  wait tail risks for the timer comparison. The host IPC contract passed
  with ASan, UBSan, leak checks and TSan. The four-CPU requests and
  eight-CPU SMP tests used the identical selected kernel and archive.

- The [wait study](../benchmarks/coordination/waits/README.md) includes
  192 paired timing boots of the selected layout, 12 odd-CPU runs and
  40 post-growth controls. The volume, EFI and SMP tests used the same
  kernel with expanded cancellation tests. Host scheduling, IPC and VM
  ownership passed ASan, UBSan, leak checks and TSan. The point-key replay
  passed ASan and UBSan. Standalone checks compiled 126 headers and
  24 script tests passed. The lint pass analyzed 172 files.

- Address waits. [Index replays](../benchmarks/coordination/waits/README.md)
  and the separate chain probes are complete. Host queue contracts,
  the wait benchmark, ASan, UBSan, leak checks and 24 script checks passed.
  Verified 12 initial workload boots, 14 chain profiles and eight
  shuffled profiles. Keep the latter guest for the ownership comparison.

- Placement. [One load pass](../benchmarks/coordination/placement/README.md#choosing-among-many-cpus)
  follows the multi-word singleton and event checks. Retain the idle
  handshake and wake sets. The host shootdown contracts and KVM SMP,
  nine- and 65-CPU concurrent rebind checks passed. Lint checked 170
  entries. Preserve the eight-CPU grant cost. Next compare wait indexes.

- C3 migration. [Local ownership and polling](../benchmarks/coordination/placement/README.md)
  removed per-move writer contention. The 180 ordinary and diagnostic
  boots, 27 sibling checks and 164 additional control boots retain the
  gains and IPC limits. Host registry, admission, queue, shootdown and
  IPC checks passed. KVM volume, SMP and 65-CPU wide mask tests passed.
  No new configuration switch, queue or synchronization type remains.
  The closure of C3 removes the common scheduler writer. It leaves
  same-process control and object-level coordination in place.


- [C3 validation](../benchmarks/coordination/ownership/README.md#independent-progress).
  The injected writer allows unrelated creation and retirement on two,
  four and eight CPUs. All 549 ordinary and 45 sibling comparison boots
  passed. The latter adapted the earlier independently specified guest
  to current IDs and the shared host validator. The eight-CPU disjoint
  rate rose 167% over the paired P0.6 release. Preserve the observed
  fairness costs and the four-CPU self-migration regression. KVM volume,
  EFI, topology, wide masks, 5 GiB, loader, service recovery, population,
  SMP, request and diagnostic overlap tests passed. Lint checked 169
  translation units. Header and script tests passed, as did host ASan,
  UBSan, leak and TSan checks on registries, claims, local queues and IPC.


- C3 selection. The [screening series](../benchmarks/coordination/ownership/README.md#decision-before-independent-validation)
  covers 4,236 accepted boots and 36 separate syscall probes. Retain
  dense gates, a FIFO turn on new local work at syscall return and
  the shared direct root switch. Registry, local, quiescence and IPC
  passed ASan, UBSan, leak checks and TSan. Freeze the selected kernel
  and archive before examining the separate C3 workload.

- C3 reader progress. A closed gate now rejects late readers before
  publication. One RAII pin protects a local handle operation. The IPC
  path drops its endpoint claims by scope exit before dispatch. Host
  IPC, local, registry and ownership checks passed. See [refused
  arrivals](../benchmarks/coordination/ownership/README.md#making-writer-progress-explicit)
  and [IPC handoff](../benchmarks/coordination/ownership/README.md#releasing-the-outgoing-assignment).
  A missing overlap now reports the first affected worker.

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

P0.6 is complete. The [C3 ownership study](../benchmarks/coordination/ownership/README.md)
covers the removal of the scheduler ticket and admission table. Keep
`3815470` as the single-writer control, `57d4ee1` as the first
per-process checkpoint and `21f3bde` as the revised diagnostic guest.
The [ordinary and independent results](../benchmarks/coordination/ownership/README.md#ordinary-comparison)
are now in the ledger. The [self-migration review](../benchmarks/coordination/placement/README.md#removing-process-wide-serialization-from-self-migration)
closes the C3 ownership change. [Placement and address waits](placement-and-waits.md)
are complete. The wait test archive gained a mapping race after timing.
Use a control built with the same inputs for any new comparison.

C4–C9 are complete. Use `C9` and `C9Mixed` with the earlier
`Endpoints`, `Walk`, `Clock`, `Alarm`, `LifeTLS` and `Launch`
records. Reopen the [remaining costs](../benchmarks/coordination/integration/README.md#rechecks-and-remaining-costs)
when new evidence can separate instruction layout, CPU placement and
real work on the contended destination. Keep the production IPC
protocol free of experiment selectors.
