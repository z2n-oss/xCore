# Thread creation, migration and retirement

## What each measurement includes

Use the [pinned KVM comparison](README.md#measuring-unrelated-interference)
at two, four and eight CPUs. Keep the release archive, CPU map, guest
arguments and host drivers constant within a series. Each timed boot has
one warmup and nine samples. Lock profiles run three invocations without
mixing instrumented results into the latency series.

| Workload | Timed interval | Correctness checks |
| --- | --- | --- |
| `sysbench threadlife` | One creator pinned to CPU 0, a local worker and 256 complete lifetimes. A separate set of probes measures time until the creator observes user entry. | The worker checks its TLS pointer and CPU. The join result identifies the same worker. |
| `sysbench thread_remote` | The same controller with the worker pinned to the last CPU. | Both timestamps for the entry probe are on the creator. |
| `lifegroup` | Each CPU runs a different process creating, running and joining a local worker 256 times. A controller on CPU 0 releases the workers and waits for the last lane. | Require a distinct ID on reuse, successful joins, progress on every lane and resource return. |
| `dispatch transfer` | Two workers per CPU. Each performs 256 round trips to the next CPU and home. | Each leg checks the requested affinity and both the kernel CPU number and the ring header. A TLS marker must survive the trip. |
| `dispatch` | Two pinned workers per CPU hand off by yielding. | Exact turn, thread identity and completed handoff count. |
| `dispatch move` | Untimed stress. Includes deadline expiry, migration, unpinning and load balancing. | Affinity, TLS, progress, expiry and final process resources. |
| `retire` | Untimed stress or lock profile. | Old thread IDs, timed waits, reply ownership, stop during final exit and resource return. |
| `interference` | Independent request channels beside repeated worker creation and retirement. | Record worker completions separately from RPC rates and latency. |

### Concurrent lifetimes

The [controller](../../../user/bench/sched/lifegroup.cpp) forks once per
CPU and keeps its original CPU. A shared memory object contains a barrier,
separate cache lines for the lane totals and a contiguous slice of latency
samples for each worker. Fork, initial startup, eight warmup lifetimes per
lane, sorting and process teardown are outside the measured interval.
The controller reads the guest TSC before releasing all lanes and again
on the same CPU after the last lane arrives. The slowest lane reports
its own interval. A lane increments its progress count only when it has
completed a join and has yet to observe the first finish. A low minimum
can indicate an imbalance even if total throughput looks good.

Take the resource snapshots at matching barriers with all child processes
alive. Free pages, live threads, processes, handles, memory objects and
requests in flight must agree. After the timed barrier each child verifies
that a second join fails and that the last worker's stack, TLS and two
ring addresses no longer name mapped pages. The shell compares resource
counts again after all children exit. These probes cover the last mappings
and repeated reuse. The public interface cannot enumerate the kernel's
entire free-slot bitmap.

### Migration

The [round-trip measurement](../../../user/bench/sched/dispatch.cpp)
includes two affinity changes and two independent CPU queries. The
starting and ending samples are on the home CPU. It deliberately includes
time waiting to be scheduled on a competing destination. Keep this
separate from the cost of two FS writes and from same-root rotation.
The controller also times the full parallel interval. At eight CPUs the
run includes 4,096 round trips and 8,192 completed migrations.

## First separation of publication and join

The [132-boot screen](parallelstart/lifegroup.csv) uses the same guest
archive and host drivers. Start each candidate separately from
`groupref`, the process-scoped kernel before the payload copy change.
`groupreg` reserves the private slot under an empty writer scope.
`groupmap` builds a reservation with guarded stack and both rings under
the process VM lock. It takes one writer ticket for allocation and
publication only after mapping succeeds. `groupjoin` retains the
original creation path. The VM guard pins membership and serializes
joins. For a live target it can register a joiner under one process
participant and let the local CPU dispatch. Retaining an exited target
for collection still requires ordered disposal.

| Build | Lifetimes per billion ticks, 2 | 4 | 8 | p99 at 8 | Scheduler acquisitions at 8 | Wait ticks at 8 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| groupref | 234,158 | 377,367 | 297,058 | 35,189 | 32,146 | 161,193,552 |
| groupreg | 241,592 | 387,690 | 307,817 | 31,857 | 32,142 | 158,406,110 |
| groupmap | 230,628 | 387,438 | 338,514 | 29,233 | 25,815 | 123,184,744 |
| groupjoin | 238,586 | 434,412 | 349,997 | 28,913 | 25,796 | 111,259,000 |

[The instrumented boots](parallelstart/locks.csv) include setup and
warmup. Three runs of eight lanes doing 264 lifetimes each contain
6,336 creations. Both of the final two builds removed roughly one
ticket per creation. Neither recovered the four-CPU rate at eight CPUs.
[Local creation](parallelstart/threadlife.csv) at eight CPUs took
7,619 ticks at the median on the original and 7,745 with late
allocation. [Remote creation](parallelstart/thread_remote.csv) rose
from 23,151 to 23,616. The [RPC rate beside churn](parallelstart/interference.csv)
also fell from 5.18 to 4.55 million. Test a combined variant,
then separate the exit that owes no delivery from peer withdrawal.

## Self-directed moves

The [60-boot screen](pinmove/transfer.csv) repeats the control as
`pinref`. `groupmove` commits the caller's own mask under its process
participant. If the mask excludes this CPU, save the registers, post
the slot to its destination and park the old CPU if empty. An external
affinity update or a pending change still uses ordered control.

| CPUs | Original interval | Self move interval | Original p99 | Self move p99 | Original tickets | Self move tickets |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 1,491,995 | 1,651,743 | 6,255 | 15,254 | 6,437 | 292 |
| 4 | 3,460,145 | 4,283,444 | 24,751 | 23,611 | 12,648 | 349 |
| 8 | 6,419,313 | 4,657,115 | 32,567 | 26,434 | 25,065 | 475 |

The [ticket count](pinmove/locks.csv) confirms the intended removal.
[Local rotation](pinmove/dispatch.csv) changed little. The two-CPU
median round trip fell from 5,704 to 4,898 ticks, yet the tail more
than doubled. Compare parking with a post followed by a bounded poll
and measure actual hits before choosing.

### After publishing a migration

[75 boots](movepolicy/transfer.csv) repeat ordered moves and local
moves followed by an immediate park. `movepoll` changes only the empty
CPU continuation. `moveagain` also leaves the assignment set while
reusing the ordinary publication helper. `movepost` updates the CPU
and ring view and posts the slot directly. A migrating thread remains
scheduled throughout. There is no wake result to prepare. Every variant
saves the full live register state before the post.

| Build | Two CPUs, interval / p99 | Four CPUs, interval / p99 | Eight CPUs, interval / p99 |
| --- | ---: | ---: | ---: |
| moveref | 1,513,443 / 6,805 | 3,314,975 / 26,032 | 6,461,215 / 32,885 |
| movepark | 1,801,748 / 15,769 | 4,266,122 / 24,640 | 4,745,495 / 27,050 |
| movepoll | 1,304,050 / 6,472 | 1,327,036 / 6,699 | 1,464,445 / 7,164 |
| moveagain | 1,292,963 / 6,347 | 1,337,135 / 7,052 | 1,482,803 / 7,330 |
| movepost | 1,257,328 / 6,236 | 1,312,727 / 6,575 | 1,445,357 / 7,024 |

The [eight-CPU estimates](movepolicy/handoff.csv) include 10,488
polls across four boots of `movepost`. Of these, 10,029 admitted work
and reused the active root. Eight-CPU [scheduler acquisitions](movepolicy/locks.csv)
were 478 with immediate park and 486 with polling. The latency difference
persists while ticket counts are nearly unchanged. Keep the bounded
poll after a migration, without forwarding a live-register identity.

## Removing tickets from a full lifetime

The [165-boot comparison](reclaim/lifegroup.csv) begins with
`rawlife`, the same kernel as `groupref`. `pairedlife` combines
preparing the mappings first with registering a join under the VM guard.
`quietlife` adds early exit publication under a process participant and
endpoint claim for a thread with a known joiner, no outstanding requests
and no unread completions. It releases those claims before unmapping.
An ordered step still handles address waiters, membership and reuse.
`atomiclife` also moves slot reservation and initialization outside
the writer using striped atomic bitmaps. `freshlife` further publishes
the new slot under a process participant. It checks newly occupied
directory entries on ordered reply paths.

| Build | Lifetimes per billion ticks, 2 | 4 | 8 | p99 at 8 | Minimum progress at 8 |
| --- | ---: | ---: | ---: | ---: | ---: |
| rawlife | 242,022 | 375,527 | 301,076 | 35,028 | 246 |
| pairedlife | 237,636 | 422,690 | 407,981 | 29,629 | 231 |
| quietlife | 239,805 | 458,433 | 496,674 | 19,924 | 225 |
| atomiclife | 240,323 | 419,360 | 650,540 | 14,415 | 190 |
| freshlife | 250,746 | 487,145 | 697,228 | 12,525 | 179 |

At eight CPUs the last candidate more than doubled aggregate throughput
and reduced the pooled p99. A slower lane completed only 179 of its 256
lifetimes before the first lane finished, against 246 on the original.
At four CPUs [concurrent RPCs](reclaim/interference.csv) fell from 2.07 to
1.36 million while background joins increased from 174 to 253. The
[local](reclaim/threadlife.csv) and [remote](reclaim/thread_remote.csv)
single-creator medians changed far less. See the [lock profile](reclaim/locks.csv)
for admissions and waiting cycles.

### Review before integration

A scan of independent free-slot words can observe a false exhaustion
when one stripe gains a slot before another loses its last one.
A faster reservation is useful only with exact capacity semantics
and without premature reuse of a departing thread's slot. Keep these
implementations experimental. Prefer a single ownership boundary, one
recheck before committing mappings and the same unmap-before-wake
order for every waiting joiner. Avoid a second per-CPU copy of the
live-thread count if an exact snapshot already excludes membership
changes. Retest fairness and interference before selecting.

## Integration criteria

Retain the earlier controls. Check the following ownership changes in
isolation with the selected IPC code. Use the same guest archive across
controls. Count total dispatches as well as lock acquisition, conflict
and wait time. Run the user-visible lifetime checks on KVM and reserve
an independent load until the selection is frozen.

1. A self-directed migration transfers an existing assignment. Save
   the live frame before posting. An unrelated wake can invalidate an
   old timer and run the waiter elsewhere. Read the affinity only after
   the wait claim and the final check of timer ownership. A sleep has
   only the arming CPU as its normal waker.
2. A running process's VM guard serializes join edges and membership.
   Prepare a worker's private stack and queues before reserving an
   identity. The mapping owner rolls back uncommitted ranges after
   releasing scheduling ownership. A failed creation must consume no
   handle, assignment or published identity.
3. Detach and reclaim before posting the joiner. A stopping process
   counts all remaining assignments, including the departing owner.
   Never reuse a thread slot until its last CPU has dropped the assignment.
   Test a stop in the reclamation window and a stale ID after reuse.
4. Compare the writer-owned bitmap with CPU-preferred reservation and
   independent atomic stripes. One attempt can inspect each original bit
   at most once. No participant may spin indefinitely on one line.
   Returns still hold the writer. A second scan with the writer can
   therefore establish exact exhaustion while concurrent reservations
   can only remove bits. Preserve exact statistics under full coverage.
   Check the process limit with a global slot available and the global
   limit with process capacity left. Exercise a retry on the same
   failed object after a join.
5. Compare minimum progress with both the unmodified lifecycle and
   the fastest historical candidate. A worker completing more joins
   beside another service changes the interference load. Report work
   completed on both sides and recheck independent traffic separately.

### Dependency on queue ownership

A fast exit for an already joined worker needs exclusive access to
the worker's completion state. The C2 implementation uses the process
endpoint claim for that queue. Any split between an origin queue and
the target mailbox in C4 must move the exit check to the actual queue
owner too. Check a concurrent late reply while registering exit. The
last reference and the final mapping must survive until the check has
excluded that publisher.
