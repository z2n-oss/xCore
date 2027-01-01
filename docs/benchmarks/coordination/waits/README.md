# Waiting on an address

## The cost of shared chains

At `1b30619`, 128 ticket queues cover all address spaces. A collision
affects both lock ownership and the walk to a matching key. Each
process also allocates 1,040 bytes for cancellation. Two 1,552-byte
process link records fit a metadata page. Each thread already has two
sets of links. The bucket uses the primary links until a wake can
reuse them for CPU delivery.

[Diagnostic boots](legacy.csv) sample CPU-local counters at shutdown.
Include startup, one warmup, nine invocations and shutdown. Count an
attempt each time an admitted caller tries a bucket. A shared claim
can fail later, so one call can contribute several attempts. The
counter for an empty search means a null starting pointer. A continued
prefix scan also counts as a search. No diagnostic times rank candidates.

* In eight-CPU contention 20,455 of 20,797 searches started empty.
  There were only 342 matching nodes. In shared relays 24,381 of
  65,961 bucket attempts failed. The walk found 20,736 matches in
  20,736 visits. An index alone cannot remove this synchronization.
* The first collision test woke almost in registration order. Its
  15,360 deliveries needed only 28,730 node visits. [Shuffling](shuffle.csv)
  each wave before timing increased that to 752,940, or 49 visits
  per delivery. The dense control used 20,062. Preserve both results.
  Use shuffled waves for selection.
* In the shuffled independent-process case, callers lost 5,013 of
  169,052 bucket attempts even though they share no private addresses.
  This includes barrier traffic. Compare the same-process and alias
  cases separately before choosing a synchronization scope.

## Comparing indexes on the host

Build `waits-bench` in release mode. On this host run
`taskset -c 2 build/release/waits-bench` with the four orders forward,
reverse, reverse and forward. Pass `reverse` to reverse index order.
Reserve `unseen` for the final check. All candidates see identical
shuffled keys, precomputed requests and 64-byte waiter records.
Compare returned node identities and completion order. An independent
[contract test](../../../../tests/host/local.cpp) checks the tree
height, parent pointers, ordering, range lookup, arbitrary unlink
and immediate reuse during prefix delivery.

[The first replay](host.csv) removes one waiter at a time. [The second
replay](prefix.csv) splices a batch with one index update before
delivery. Each table gives the median of four run statistics per
operation. The `ticks` column divides a separately timed loop by
the number of operations. Individual p50 through maximum include a
pair of serialized TSC samples. The maximum column is the median of
the four run maxima. For short registration and drain loops even the
bulk result includes significant timer overhead. No host timing includes
admission, dispatch or locks.

| Wake and requeue, ticks per operation | 128 chains | Flat hash | Embedded AVL | Pooled AVL |
| --- | ---: | ---: | ---: | ---: |
| One key, one waiter | 38.8 | 18.2 | 12.3 | 17.0 |
| 4,096 distinct keys | 229.3 | 133.7 | 356.4 | 395.1 |
| 512 keys in one old bucket | 946.6 | 122.4 | 250.1 | 261.1 |
| 512 keys at one flat home slot | 65.9 | 2,117.0 | 257.5 | 254.9 |
| One key, 2,048 waiters, batch of eight | 123.2 | 154.2 | 97.4 | 117.0 |
| 512 keys, eight each, skewed batches | 301.2 | 167.3 | 538.9 | 388.4 |

A batch removes up to eight waiters and individually registers them
again. In the skewed trace nine of ten requests select among four
keys. One splice reduced embedded AVL time from 982.8 to 538.9 ticks.
The remaining work includes eight independent searches to register
the waiters. A free list of ready-made queue records avoids repeated
head transfers but still needs a lookup. It reserves one 64-byte
record per distinct live key in this favorable test. A real pool
also has allocation, synchronization and failure costs.

[Work counts](work.csv) come from a separate instrumented replay of
the bulk loops. Visits count examined occupied nodes for the tree and
chains, and examined slots including the last hole for hashing. Hash
deletion probes are separate. A transplant includes either moving a
successor or changing a head. For 4,096 keys the flat table grew
11 times, moved 6,141 entries on growth and shifted 10,720 on removal.
The AVL made 15,675 rotations. Deliberate flat collisions caused
5,161,978 shifts in the 512-key trace. These totals include repeated
fill and drain to obtain at least 4,096 samples per operation.

The flat table starts with four inline slots. It doubles at 75%
occupancy and returns its array when empty. At 4,096 keys it has
8,192 16-byte slots. One surviving key retains 128 KiB until the
next drain. Tree storage is an eight-byte root and a 40-byte hook in
each waiting slot, including the unused hooks of duplicate waiters.
An active head can move without a rotation. The last removal needs
bounded logarithmic repair. The hash has faster ordinary large lookups,
linear worst-case probes and occasional full rehash. Neither the
old cancellation table nor the benchmark's preallocated record pool
should become a per-process reservation.

## Guest controls

The [guest workload](../../../../user/bench/sched/waitset.cpp) uses one
controller with 4 or 192 keys, two deliberate hash collision sets,
or batches of eight from 96 sleepers on one key. The parallel cases
use one pinned controller and 16 workers per CPU. Compare distinct
addresses in one address space, separate address spaces and shared
offsets woken through a second mapping in the neighboring process.
Each measured batch includes any retries and yields to reach its
delivery count. Every thread must return exactly the expected number
of times. CPU 0 clocks the interval between barriers. The driver
checks per-lane progress, quantile ordering and recovery of free
pages, processes, threads, regions, handles and in-flight messages.

Keep `wait_stagger` out of selection. It has nineteen workers per
CPU, a hot subset and dispersed keys, a shuffled order and staggered
yields. Keep the same guest code, TSC boundaries and CPU pinning
when changing the kernel. Measure locks in separate images. The two
single-lane collision cases touch more pages than the dense case.
Compare implementations on each trace independently.

## One lock per owner

The [first guest comparisons](scope.csv) use two reversed boot orders.
Each row pools eighteen invocations per release. The two-CPU trials
use the same private or shared owner, ticket lock, process coverage,
deadline handling and FIFO removal. `fixed` identifies the old shared
chains. `avl` embeds the tree hook in each thread. `hash` stores the
head's slot index in that thread. It uses four inline records, then
one page for 256 slots. Larger sizes can grow through the existing
page directory. Prepare all new storage before moving any head.
Release it on the last removal. For cancellation by address, begin
after a hole and check slots in order, revisiting a removed key's
slot after backward shifting. The tested guest uses up to one spill
page per owner. Larger flat tables were measured on the host.

| Two CPUs, elapsed relative to fixed chains | AVL | Flat hash |
| --- | ---: | ---: |
| Four keys | +2.3% | −0.6% |
| 192 dense keys | +20.6% | +14.8% |
| Old bucket collision | −18.4% | −21.4% |
| Flat home collision | +17.4% | +155.1% |
| One key, 96 waiters | −1.9% | −0.2% |
| Separate processes | +12.2% | −1.4% |
| One process on both CPUs | +69.2% | +18.3% |
| Shared object on both CPUs | +88.9% | +48.9% |

The flat variant improves throughput with many distinct live keys.
On the dense trace its p99 rose 15.8% versus the control as the tree
lowered p99 by 16.6%. The tree lost 82.1% on dense p99.9. A single
invocation supplies only 1,536 samples here. Keep both tails.
Clustering the linear probes caused a larger loss than the observed
dense gain. The host's hash advantage at thousands of keys warrants
another comparison if individual queues see that population after
splitting the synchronization domain.

Ownership alone does not suffice. Under the tree's one lock per owner,
the eight-CPU independent-process case lost just 9 word claims versus
6,394 for the original chains. Separate addresses in a single process
lost 753,522 versus 7,588. The alias case lost 2,382,031 versus 10,158
and queued for 61,971 acquisitions versus one. These are counts for
the three invocations in the separate profiling boot. Elapsed time
in the ordinary alias runs increased 10.3 times. Reject a single
lock per owner. Keep per-key queues and change synchronization first.

## What the balancing policy changes

Two trees use the same 40-byte hook, FIFO operations, exact key, parent
pointers, row order and upper bound on each wake. The [host replay](trees.csv)
compares just those two implementations in one executable, in forward,
reverse, reverse and forward order on CPU 2. Both pass parent, ordering,
FIFO replacement and randomized deletion checks. The color version
also checks equal black heights, a black root and no red child of a red
node. These experiments use the red-black repair from the VM without its
gap calculations or neighbor list.

| Bulk ticks per operation | AVL | Red-black |
| --- | ---: | ---: |
| Hit, 4,096 keys | 106.01 | 106.37 |
| Miss, 4,096 keys | 101.69 | 104.62 |
| Cancel and requeue, 4,096 keys | 257.66 | 183.49 |
| Wake and requeue, 4,096 keys | 347.33 | 271.80 |
| Batch of eight, one hot key | 94.33 | 92.50 |

The [guest comparisons](interventions.csv) show why this cannot be
decided from a read fraction alone. With one lock per owner
(`colors`), red-black reduced dense elapsed time by 3.9%. With separate
lanes (`paint`) the difference shrank to 1.3–1.7%. Eight-CPU parallel
p99 rose 10.1% and relay time rose 7.5%. A [separate count](operations.csv)
in the final layout found zero rotations in relays. The relay loss
therefore needs a synchronization and layout comparison, independent
of the number of rotations.

The counts include one warm-up and nine measured invocations. A find
is a prefix selection. A busy claim can cause another selection.
An empty selection includes both a missing key and an empty lane.
The dense run inserted and removed 15,360 distinct heads over time
and made 8,690 rotations. The hot run had 92,160 registrations but
only 10 new heads, 11,510 head moves and zero rotations. Contention
had 20,419 misses in 20,560 lookups. Tree height matters little in
these last two cases.

Share [red-black link repair](../../../../kernel/index/rb_links.hpp)
between VM ranges and wait heads. The two owners select their link,
color and successor representations at compile time. Only the VM
supplies subtree refresh. This keeps the improved large mutation cost
and removes a second balancing algorithm from the kernel. A wait tree
still has no interval or neighbor maintenance.

## Separating ownership from index width

[Partition and coverage](interventions.csv) preserve the same guest
archive. Each activated owner gets a page of cache-line lanes with
independent ticket locks and trees. The number of lanes governs possible
parallel writers within that owner. There is no bound on addresses per
lane. The first variant (`stripes`) kept a shared alias cancellation list
per process. Eight-CPU alias elapsed time fell from 10.3 times the control
to 1.13 times in the partition study. It still had to claim the process
route to register each shared wait.

For the coverage comparison, use the list as a control and derive the
affected offset range from the retiring mappings instead (`maps`).
That eliminates both the list and the route acquisition at registration.
On eight CPUs, a separate profile recorded 49,739 route acquisitions
and 40,569 misses with the list, versus 25,116 and 11 without. The old
chains made 25,119 acquisitions. In ordinary timing the alias loss went
from 17.4% to a 0.5% gain. A shared timeout still claims the route and
pins its backing object until it unlocks. Revoking a mapping now checks
other aliases in each overlapping FIFO. A stop can still unlink a known
waiter directly.

### Aligned keys

The first lane hash folded the low halves of a multiplicative hash.
With a 64-byte stride starting at zero the first eight lanes were
0, 31, 63, 31, 63, 31, 62 and 30. This produces avoidable conflicts
among independent cache lines. The `dispersion` study takes the high
bits of a multiplicative hash of the word number (`spread`). In a
separate eight-CPU contention profile the failed word lock attempts
fell from 1,729 to 36 against 43 in the old system. The four-CPU relay
loss fell from 41.5% to 18.4% in this pair. The eight-CPU relay result
changed from a 9.3% loss to a 19.0% gain. Both are sensitive to CPU
scheduling. Distinct private keys in one process still contended.

The `skips` study tried sampling both the lock and the root before
claiming an empty lane. The profile showed 1,341 acquisitions against
7,029 on eight CPUs in contention. Wake elapsed time rose relative
to `spread` and relay p99 rose as well. Keep the simple locked comparison
once the owner has a directory. This also avoids a new ordering
requirement between the two observations.

## Selected layout

A private directory placed next to the local reader counters can
share a line with a writer. The `location` comparison moved its one
pointer into padding of the 3,904-byte process. This removed an
indirection and a wrapper. It did not isolate the cost of cache misses.
Eight-CPU private parallel p99 went from 15.6% above the old chains
to 3.4% below them. Time was still 3.6% above them. Profiled misses
on the lane lock fell from 16,359 to 12,712 against 9,648 on the old
chains. Prefer direct ownership for its simpler lifetime. Keep this
as a measured partial improvement.

| Object | Old bytes | New bytes |
| --- | ---: | ---: |
| Process | 3,904 | 3,904 |
| Additional process storage | 1,552 | 512 |
| Thread | 2,368 | 2,432 |
| Region | 72 | 80 |
| CPU with four translation entries | 768 | 768 |

The additional record now holds just reader counters. Seven fit a page.
A thread still occupies one frame. Region slab capacity falls from 56
to 50. First use costs one 4 KiB page per active address space or
shared object. Concurrent first use can temporarily allocate more
pages. Only the winning page stays until process reset or the last
region release. Draining all queues retains this one page even when
there are no waiters. It never grows with the historic number of
addresses. This is costlier for owners with a single wait. It avoids
reclaiming a lock under another CPU and charging unrelated inactive
owners. A host race checks one retained page and final release.

### Release comparison

The [selected runs](selected) pair `fixed` with `direct`. The latter
uses one red-black implementation with no VM summary work on waits.
Each workload has two boot orders on 2, 4 and 8 pinned KVM vCPUs.
These are 192 ordinary boots drawn from the two-CPU follow-up,
the four/eight-CPU location study and the remaining selected cases.
All use the same guest archive and runner. The results below are
relative changes of pooled medians. Negative elapsed or latency
changes mean less time. The [ledger](../../baselines.md) retains
separate measurements of throughput and tails.

| Test | 2 CPUs | 4 CPUs | 8 CPUs |
| --- | ---: | ---: | ---: |
| [Four keys](selected/wait_small.csv) | +0.1% | +0.0% | +0.4% |
| [Dense](selected/wait_dense.csv) | +2.4% | +2.7% | +2.1% |
| [Dense p99](selected/wait_dense.csv) | −9.8% | −11.0% | −10.8% |
| [Old hash collisions](selected/wait_collide.csv) | −23.2% | −23.3% | −23.1% |
| [Old hash collision p99](selected/wait_collide.csv) | −51.5% | −52.3% | −50.8% |
| [Flat hash collisions](selected/wait_cluster.csv) | +3.4% | +3.0% | +3.9% |
| [One hot key](selected/wait_hot.csv) | +2.3% | +2.2% | +2.7% |
| [Private, separate processes](selected/wait_isolated.csv) | −1.1% | −7.9% | −12.9% |
| [Private, same process](selected/wait_parallel.csv) | −3.5% | −1.9% | +3.6% |
| [Shared aliases](selected/wait_alias.csv) | −2.4% | −0.6% | −2.4% |
| [Relay](selected/relays.csv) | +35.1% | −0.8% | +19.2% |
| [Echo and tmpfs](selected/streams.csv) | −0.8% | −2.6% | −3.6% |

The extra work on dispersed unique keys is a full head insertion and
removal, including balance repair. The red-black policy reduced the
dense penalty from roughly 5% and bounds collision cost. A hot queue
mostly pays for the extra lookup and head moves. The pooled challenger
did not improve the single hot queue. Accept these small costs for
bounded lookup and independent owner progress. Distinct keys in one
address space can still share a lane. For example, two-CPU private
parallel p99 rose 72.6% by pooled median. The two old boot medians
were 7,622 and 13,522, the new ones 13,558 and 14,070. Both new boots
had shorter elapsed time and no retries. A percentile near a scheduling
boundary can move much more than total work.

Relay remains sensitive to handoff. Both two-CPU boot medians got
longer despite fewer cycles at p99. The previous `ordinary` comparison
with the same shared algorithm and a different private directory had
a 12% gain there. The eight-CPU result lost one pair and beat the
previous placement stage by 5.8%. This does not recover the historic
best. The [mixed service](selected/interference.csv) eight-CPU p99
was 23.7% behind placement and 48.0% behind the strongest previous
trial. The actual per-pair p99 changes were +2.4% and +2.0%. Carry
these losses through the C4 handoff and polling comparison. A
layout-sensitive result cannot justify a special scheduling policy.

### Independent checks

On the [host holdout](held.csv), the flat table took 151.5 ticks
per skewed batch against 356.7 for the embedded red-black tree.
This is real headroom for a large population under one lock.
It does not outweigh the collision and growth costs at the much
smaller per-lane populations. [Odd-CPU runs](independent/wait_stagger.csv)
on 3, 5 and 7 CPUs changed elapsed time by +1.7%, +3.8% and −0.6%.
Worst-lane p99 moved +39.6%, −16.0% and +3.3%. Keep the three-CPU
case visible. A collision cannot mix queues but can delay a client.
The [post-growth check](growth.csv) found up to 1.1% extra elapsed
time for separate processes and 0.2% for four keys. The longer
four-CPU relay p99 (+49.4%) and eight-CPU grant p99 (+15.3%) need
to remain visible with the task and IPC measurements. There is no
scan of the task high-water mark in wait admission or delivery.

The new guest checks for partial revocation and final mapping races
changed only the archive after selection. The system tests used the
identical selected kernel. The release images retain the same queue
implementation.
