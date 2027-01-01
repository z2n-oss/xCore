# Kernel review at `f85044d`

> This review describes the system before C3. The [current coordination
> protocol](adrs/0005-smp-transitions.md#coordination) and [measurements](benchmarks/coordination/ownership/README.md)
> cover the replacement of the shared writer queue. [Wait directories](adrs/0005-smp-transitions.md#word-waits) have also replaced the global hash chains.

xCore already gives each CPU control over the running thread and its
ready queue. Its main scaling risk is the **one queue shared by all
ordered writers**. Even writers working on disjoint processes wait for
each other. This review distinguishes source observations from older
KVM results and proposals for the [next stages](plans/concurrency.md).

## What runs where

The [architecture tour](architecture.md) follows a shell command. The
kernel isolates tasks, checks capabilities, maps images and memory,
dispatches traps and transports asynchronous messages. User processes
own service policy, the UART driver, tmpfs, the shell and dynamic linking.
Counting tracked files with `cloc` gives 4,821 C++ lines, 3,946 header
lines and 184 assembly lines under `kernel/`. Shared headers live outside
that count. The most consequential coupling is between task lifetime,
message delivery and scheduling.

| Owner | Local work | Where independence ends |
| --- | --- | --- |
| [CPU](../kernel/sched/cpu.hpp) | Current registers, runnable FIFO, load accounting, IPC scratch and wake batching | Peers [post assignments](../kernel/index/local.hpp) to its inbox. Ordered writers edit control links. Placement can inspect all eligible CPUs. |
| [Thread](../kernel/ipc/state.hpp) | Submission and completion rings, outstanding requests and one wait | An accepted request remains in its sender's storage. The destination links it into its mailbox. Reply, cancellation and disconnect must consume the same credit at most once. |
| [Process](../kernel/task/process.hpp) | VM guard, handle banks, membership and one endpoint | Every receiving thread shares that endpoint claim. Thread creation, join, stop and retirement still need the ordered writer. |
| [Deadline heap](../kernel/sched/timer.cpp) | Local insertion and expiry | Remote completion erases a timer under the destination heap lock. Address waits share 128 global buckets at this revision across the machine. Collisions cost a list walk. |
| [Frame arena](../kernel/index/frame_bands.hpp) | Allocation starts at the local arena. Returns batch by home arena. | Remote returns take the home lock. Exhaustion can search every arena. |

A sender posts an assignment with compare-and-exchange. The destination
CPU detaches a batch with a single exchange and restores FIFO order.
This avoids a shared ready queue. Remote producers targeting one inbox
can still compete for its cache line.
[Wake coalescing](../kernel/sched/wakes.hpp) reserves a row per issuing
CPU and visits only touched words. Its storage grows quadratically,
but totals 16,320 bytes for 255 CPUs at the current [xAPIC limit](benchmarks/coordination/capacity/widths.md).
[Compact alternatives](benchmarks/coordination/capacity/wakes.md) gave
inconsistent results. Retain the existing rows for this backend.

## How close is this to the big kernel lock?

Early Linux SMP serialized almost all kernel execution under the
[BKL](https://www.kernel.org/doc/ols/2004/ols2004v2-pages-195-208.pdf).
Its [later semantics](https://lwn.net/Articles/86859/) allowed recursion
and automatic release across sleep. xCore's
[`scheduler_lock`](../kernel/sched/scheduler.cpp) has a narrower scope.
It couples independent writers in much the same way. Two details matter.

1. **Writer order.** [`TaskGuard`](../kernel/task/lock.hpp) first takes a
   [FIFO spin ticket](../kernel/sync.hpp). Local interrupts are masked.
   Waiters service pending translation requests. Arrivals write a
   shared ticket counter next to the counter polled by all waiters.
   A guard can expand its scope or explicitly release and reacquire
   around slow work. Writers share the closure list, registry updates,
   control links and lifecycle records.
   Removing the ticket alone would break these ownership rules.
2. **Admission.** A short operation publishes the gates it needs in
   [one row per CPU](../kernel/task/owners.hpp). A writer closes affected
   gates and checks every CPU row. Each row has room for the caller
   and up to 16 peers. Only intersecting participants delay a scoped
   drain. Unrelated participants can proceed. An extension can repeat
   the scan. Waiting time depends on the last participant to leave.

[Local rotation](../kernel/sched/scheduler.cpp), simple register calls,
ordinary faults in separate VMs and uncontended [IPC](../kernel/sched/handoff.cpp)
can all make progress without the ticket. A process holding a device handle
or acting as supervisor skips the claimed route for its own nontrivial
IPC entries. Device IRQs, explicit cancellation and ordered fallback
share the writer with task management.

Only [shutdown and statistics](../kernel/task/syscall.cpp) request
`all_owners`. This closes admission for every process. CPUs can still
execute other work. Even an ordinary statistics call pays this cost.
The [IPC and handle deltas](../kernel/ipc/ipc.cpp) need a consistent
cut for exact balances. An operation can start and finish on different
CPUs. CPU and free-memory samples are taken after reopening. The whole
record therefore has no single snapshot instant.

### What the counters establish

These are two earlier eight-vCPU KVM control boots at
[`e88dc78`](benchmarks/coordination/capacity/wakes.md). Counts cover
the entire instrumented boot, including startup and teardown.

| Control | Tickets queued / acquired | Closures that waited / recorded |
| --- | ---: | ---: |
| Cross-CPU IPC (`rowbase`) | [257 / 681](benchmarks/coordination/wakewords/locks.csv) | [1 / 1,086](benchmarks/coordination/wakewords/drain.csv) |
| Word relay (`cpb`) | [72 / 393](benchmarks/coordination/wakecompare/locks.csv) | [0 / 630](benchmarks/coordination/wakecompare/drain.csv) |

[Closure records](../kernel/diag/contention.cpp) include extensions
and empty initial scopes. A scan can cost time without finding a live
participant. These observations justify measuring writer serialization
separately from reader drain. They cannot establish how much time the
current release spends in either or how many queued writers were independent.

[Separating the two ticket counters](benchmarks/coordination/scopes.md#writer-queue-decision)
onto distinct cache lines raised eight-CPU lifetime throughput by 16.4%
in an earlier study. Two-CPU grant throughput fell 17.2% and four-CPU
mixed IPC elapsed time rose 19.1%. The experiment also changed code
placement. First reduce how often independent writers touch this line.

## Where the design is getting complicated

The reviewed scheduling and IPC paths contain no dispatch keyed to
a benchmark, fixed CPU count or test topology. The risk lies in selecting
policy from pooled results and in maintaining several ways to commit
a batch.

- **Keep the shared invariants.** [IPC entry](../kernel/ipc/ipc.cpp)
  freezes the offered prefix once. A uniform batch can publish its
  tail once. A mixed batch preflights claims, then uses the same
  per-entry loop as ordered delivery. A failed preflight commits
  no messages. Rechecking a binding after extending admission and validating
  a full reply token protect reuse. Removing those checks changes behavior.
- **Keep local capacity local.** A fixed ring depth bounds a single
  submission. The [handle banks](../kernel/cap/handles.hpp) partition
  contention independently of table size. A [grant batch](../kernel/cap/objects.cpp)
  reserves space before publication and can share a reference update
  across repeated transfers. Neither mechanism requires a fixed task count.
- **Scrutinize repeated work.** Mixed requests can resolve a destination
  in both `try_group` and `submit`. The uniform route has separate
  credit and capacity checks. Keep a single specification for partial
  progress, errors and grant rollback. An earlier
  [cached destination array](benchmarks/coordination/acceptance.md#order-of-endpoint-acquisition)
  added stack usage and a second submission interface. Reintroducing it
  would require new evidence.
- **Separate mechanism from constants.** The [32 admission attempts](../kernel/sched/admission.hpp),
  [256 idle polls](../kernel/sched/scheduler.cpp) and [16 private word
  probes](benchmarks/stabilization/README.md#private-wait-probes) cover
  different races. In an [earlier comparison](benchmarks/coordination/simplification.md#destination-discovery-retries-and-idle-polling)
  immediate parking lost 45% of eight-CPU independent throughput, yet
  improved four-CPU mixed p99. Preserve the measured mechanism. Exact
  iteration counts and the local backlog preference in `choose` deserve
  fresh scrutiny as ownership changes. Track idle cycles and runnable
  wait alongside throughput.
- **Measure the slowest client.** In the [independent C2 study](benchmarks/coordination/acceptance.md#decision-and-remaining-costs)
  the eight-CPU E profile cut writer acquisitions from 4,482 to 1,226
  while failed route claims rose from 3,361 to 69,581. On F, pooled
  p99 fell from 307,588 to 139,118 ticks while worst-lane p99 rose
  from 710,823 to 780,405. Forcing FIFO turns helped the slow lane
  but reduced throughput. The fairness question remains open.

## Where the design is too coarse

1. **Lifetime and control.** [Stop and reclaim](../kernel/task/process.cpp)
   walk the affected members, children, handles and requests. Much of
   that work is necessary. Sharing the writer while unlinking them makes
   unrelated jobs pay for it. The stable [directory](../kernel/task/storage.hpp)
   separates generations from payloads, but still relies on a single
   writer for publication and retirement. Directory metadata tracks
   historical peak use. [P0.6](plans/capacity.md) must account for it.
2. **Endpoint ownership.** A [port](../kernel/ipc/port.hpp) can survive a
   restart, but the [mailbox](../kernel/ipc/endpoint.hpp), listener,
   notifications and all receivers share one process claim. More workers
   still contend on the same delivery state. Separate the lifetime of
   a receiving endpoint from that of the process before adding more
   fast paths. Preserve FIFO, bounded queues, cancellation and the last
   grant release across shutdown.
3. **IRQ and time.** The [x86 adapter](../kernel/arch/x86_64/platform.cpp)
   directs external IRQs to the bootstrap CPU through the I/O APIC. [Delivery](../kernel/device/devices.cpp)
   masks a line and delivers an event under ordered control. CPU 0
   [advances system time](../kernel/sched/timer.cpp) by 5 ms per local
   timer interrupt. Delayed ticks
   can delay unrelated deadlines. Separate line ownership and pending
   notification from dispatch, and elapsed time from the preemption
   quantum. Preserve acknowledgement and revocation across driver restart.
4. **VM and reclamation.** Each VM serializes edits and faults.
   [Targeted invalidations](../kernel/vm/residency.cpp) can overlap
   [range metadata edits](../kernel/vm/vm.cpp), then wait for each
   [acknowledgement or departure](../kernel/vm/tables.cpp). [Full eviction](../kernel/sched/context.cpp)
   can spin on the last resident. Separate deferred freeing from permission
   changes that must take effect before return. Preserve the VM-before-task
   [lock order](../kernel/sched/dispatch.hpp) and cooperative progress.
5. **Authority and loading.** The [root handle](../kernel/cap/objects.cpp)
   combines launch, management, hardware, boot-file and power rights.
   The kernel also recognizes the supervisor by role and stops if it
   dies. The [image loader](../kernel/task/loader.cpp) resolves the
   interpreter and maps the read-only archive for dynamic programs.
   This matches the [native contract](specs/runtime.md). For independent
   delegation, consider object-specific management rights and granting
   only the required images. Keep the initial bootstrap small.

Microkernels make different trade-offs. The [seL4 FAQ](https://sel4.systems/About/FAQ.html)
describes global locking for tightly coupled cores. Its [interrupt API](https://docs.sel4.systems/Tutorials/interrupts.html)
separates IRQ authority, notification and acknowledgement. [Zircon](https://fuchsia.dev/fuchsia-src/concepts/process/program_loading)
shows how ordinary loading can move into user space. The relevant test
for xCore is whether unrelated work can progress while preserving
isolation, bounded resource use and recovery.

## Next decision

Finish [capacity validation](plans/capacity.md#sequence-and-acceptance)
before changing the lifetime protocol. Then follow the
[writer retirement criteria](plans/concurrency.md#writer-retirement-criteria).
Compare with both the preceding and best historical controls. Keep
the [provisional diagnostic results](plans/review.md#provisional-kvm-evidence)
separate. The four-CPU snapshot regression remains unexplained.
