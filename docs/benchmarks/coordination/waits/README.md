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
