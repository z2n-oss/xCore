# System and kernel benchmarks

The [command study](system/coreutils.md) measures separate ELF launches and the cost of redundant file metadata queries.

The [storage study](storage/README.md) compares FAT32 chain traversal across sequential, mixed, fragmented and reverse access.

The [credential study](subjects.md) measures IPC admission, optional subject queries and queue layout.

See the [GNU Bash probe](bash-probe.md) for target source compatibility and host isolation.

See [runtime foundations](foundations/README.md) for post-release Clang and LLVM measurements.

The [baseline ledger](baselines.md) keeps comparable results across
stages. The [U9 investigation](regressions/README.md) separates the two
service lanes and the costs of constructing requests and responses.
The [stabilization experiments](stabilization/README.md) describe the
paired KVM workflow and compare the kernel before and after the module split.
The [scheduling study](coordination/README.md) measures interference
between independent IPC and task retirement. The [thread context
experiments](coordination/thread.md) isolate real pointer writes,
switching, user TLS and worker lifetime.

## Address ranges

The profiling build records actual kernel operations without putting counters
in the normal boot image. Reproduce a sample in a release build with KVM.

```sh
xmake f -m release
xmake build profile
XCORE_ACCEL=kvm XCORE_CPUS=4 xmake run profile
xmake build index-bench
xmake test index-bench/indexes
build/release/index-bench build/release/index-4.trace build/release/boot.xar 42 > four.csv
```

Use eight CPUs, `index-8.trace` and seed 97531 for the second run. Keep each
trace with its own boot archive. Set `XCORE_BENCH_CPU` to pin the replay to
a particular allowed host CPU. The default pins the calling CPU.

The [four-CPU recording](structures/ranges-4.csv) and [eight-CPU recording](structures/ranges-8.csv)
came from the pre-index system. Replay grouped operations by address space,
preserved their order within each space, folded consecutive insertion searches
and modeled teardown as individual erases. The production kernel can discard
a whole index without balancing it. The mixed sets had 7,337 and 10,759
operations, peaking at 46 and 70 live ranges. Subsequent builds may record
different operations and counts.

| Candidate | Four-CPU mix | Eight-CPU mix | Lookup 4096 | Edit 4096 | Gap 4096 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ordered list | 9.37 | 18.72 | 8007 | 5354 | 12059 |
| Sorted vector | 10.28 | 13.48 | 36 | 401 | 2004 |
| AVL | 13.28 | 17.60 | 46 | 114 | 1455 |
| Red-black | 11.22 | 16.43 | 42 | 97 | 1602 |
| B+ fanout 16, linear | 12.62 | 22.30 | 46 | 90 | 575 |
| B+ fanout 32, four-key steps | 12.69 | 22.30 | 47 | 92 | 482 |
| **Inline 127 then red-black** | **7.74** | **11.12** | 42 | 98 | 1594 |

The current [range index](../../kernel/index/packed.hpp) keeps the packed
leaf and a [red-black tree](../../kernel/index/red_black.hpp). The AVL
and stepped packed-leaf comparisons can be replayed at `c034a0a`.

Numbers are median **host nanoseconds per index operation**. The last three
columns are synthetic workloads with the second seed. Edits count a search,
an erase and an insert as three operations. Gaps vary size, starting address,
alignment and phase. The B+ tree groups hole widths together and wins the
highly fragmented gap test. A sorted vector has very cheap searches but moves
an increasing amount of data per edit.

The selected index reserves 3,048 bytes of inline entries per address space.
It bulk-builds a balanced intrusive tree on the next insertion. The existing
records carry all tree links and the widest preceding gap in each subtree.
After the records for two possible splits are reserved, an edit cannot fail
to allocate an index block. A phase mismatch can still require visiting
multiple candidate holes. The 127-entry choice uses both recordings, so the
second recording is a cross-check and has influenced tuning.

The x86-64 host reported Intel family 6 model 186. Replay used CPU 5, Clang
23.1.7, release optimization, loop and SLP vectorization disabled, preallocated
records and a pool for B+ blocks. The inline and B+ variants use xCore's
overlap-safe copy routine. The vector is a hosted control. The runner checks
every answer against a separate ordered-map model, warms up for at least
0.5 ms and takes nine shuffled samples of at least 3 ms each. CSV byte counts
cover the table, cache, live records and index storage when the peak count
was first reached. They exclude allocator slack and the replay driver.

For an end-to-end check, `vmtest stress` reserves 1,024 disjoint ranges, splits
each into three, checks an overlap, merges and removes each range in permuted
order. On two KVM CPUs the same test source gave these three-run medians in
guest TSC ticks per range. The comparison includes scalar memory primitives
and local coalescing as well as the index. Independent guest runs are noisy.

| Kernel | Map | Split and check conflict | Merge and unmap |
| --- | ---: | ---: | ---: |
| 8c4b110 with the new test | 6653 | 42507 | 30662 |
| Inline 127 with tree promotion | 3185 | 5503 | 4797 |

## Ready threads and timers

```sh
xmake build scheduler-bench
XCORE_BENCH_CPU=5 build/release/scheduler-bench four.trace eight.trace 3391 > scheduler.csv
```

Use the two profile outputs above for `four.trace` and `eight.trace`. Each
scheduling decision records the requesting CPU, number of runnable threads
and number eligible. [Replay](structures/scheduler.csv) reconstructs two possible
affinity distributions. Thread identities and queue history are synthetic.
Medians below are host nanoseconds per operation, including changes to the
ready set. None of the host timings include a real context switch.

The table below and the original trace replay evaluate the shared
scheduler. Current profiles record the eligible depth on the requesting
CPU. See [CPU ownership](#cpu-ownership) for the comparison in QEMU.

A compact queue holds up to eight slot and mask pairs. Larger sets promote
to shared and CPU-specific FIFO queues, with arrival order breaking ties.
The compact implementation measured 2.23 to 2.37 ns on both reconstructions
against 25.75 to 27.66 for a slot scan. A single FIFO was close for small
sets, but took 180.30 ns with 96 ineligible threads against 2.07 for the
old shared queue. The latter costs 2,664 bytes across all eight CPUs.

The [tournament control](../../bench/sched/tournament.hpp) used 912 bytes
per CPU to index deadlines by thread slot. Each change visited at most
seven levels. The synthetic tests include expirations, cancellations and
reinsertion. The current [intrusive heap](../../kernel/index/deadlines.hpp)
stores one node per live timed wait. See the [active timer comparison](coordination/capacity/README.md#active-timers)
for operation costs and storage.

| Pattern | Scan per tick | Binary heap | Tournament |
| --- | ---: | ---: | ---: |
| Two random timers | 27.18 | **1.27** | 2.75 |
| 96 random timers | 10.17 | 9.42 | **4.90** |
| 96 simultaneous timers | **4.29** | 7.24 | 4.40 |
| 16 rearms per tick, 96 timers | **4.37** | 15.67 | 8.32 |

The heap wins for a few timers. A scan amortizes well when almost every
tick changes many timers. The tournament bounds cancellation and avoids
scanning all 96 thread slots on a quiet tick.

## CPU ownership

Run these workloads from a release build. Repeat with two and four CPUs.
Use the [same CPU sets](#parallel-snapshots) for all candidates.

```sh
XCORE_ACCEL=kvm XCORE_CPUS=8 XCORE_WORKLOAD=dispatch xmake run scaling
XCORE_ACCEL=kvm XCORE_CPUS=8 XCORE_WORKLOAD=contend xmake run scaling
XCORE_ACCEL=kvm XCORE_CPUS=8 xmake run locks
```

[Dispatch](../../user/bench/sched/dispatch.cpp) runs two threads per CPU. They alternate
1,024 times each, verify the peer's sequence after each yield, and check
their thread IDs and TLS on every return. Elapsed time covers all pairs
together. The latency column measures a thread's time to yield and
observe the peer's acknowledgement. Both use TSC ticks. The [raw runs](ipc/handoffs.csv)
give nine samples per configuration. Each column below is a median.
The shared scheduler is the control at `81eb8cf`.

| CPUs | Handoffs | Shared elapsed | Local elapsed | Local with balancing | Shared p99 | Balanced p99 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 4,096 | 2,062,778 | 1,150,696 | 1,158,612 | 2,114 | 1,070 |
| 4 | 8,192 | 5,385,584 | 1,321,588 | 1,289,562 | 5,742 | 1,252 |
| 8 | 16,384 | 12,371,280 | 1,642,258 | 1,657,478 | 13,124 | 1,606 |

The CPU-local queue trades global arrival ordering for FIFO order within
each CPU. The original remote bitmap admitted a batch in slot order.
The current [inbox](../../kernel/index/local.hpp) detaches the published
list and restores FIFO order before appending it to the local queue.
A timer can move work to an eligible idle CPU. The separate
`dispatch move` test starts all workers on one CPU, widens their affinity
and requires progress on every CPU. It also moves active threads between
timer trees and then runs them with unrestricted affinity.

[Contend](../../user/bench/ipc/contend.cpp) runs one client per CPU in one address
space. Each client sends 128 batches of 16 echo requests, yields 2,048
times and participates in 256 word handoffs. It checks every cookie,
response and payload. The [measurements](system/contention.csv) include nearest-rank
p50, p95 and p99 for a batch including retries, groups of 16 yields and
one handoff iteration. On eight CPUs median total time fell from 27.36
million ticks to 19.22 million. The benefit was concentrated in yields.
Echo and wake time rose in this run.

The earlier [mailbox sweep](ipc/mailbox.csv) exposed a regression when
clients stopped taking the VM lock. On eight CPUs the baseline IPC batch
p99 of 177,142 ticks rose to 1,125,220 when callers left the root on every
contested scheduler entry. Polling for revocation during the wait reduced
that to 909,342. Moving queued data to sender slots allowed us to test
16, 32, 64 and 128 credits with the same storage cost. The median retry
counts were 36,064, 29,040, 13,264 and zero. The 128-credit run measured
98,266 ticks at p99, and the repeat measured 92,294. Two CPUs saw no
retries at any depth.

### Reading the lock report

The [instrumented image](../../bench/locks.cpp) runs three rounds of
`contend`, `parallel`, `streams` and `vmparallel`. Its [report](system/locks.csv)
includes boot and shutdown. Each CPU counts lock acquisitions, unsuccessful
try-locks and blocking acquisitions that had to wait. Wait time starts
when the owner first observes contention. Held time ends before unlock.
The last columns count acquisitions while another lock group is held.
A successful nonblocking attempt also counts as a nested acquisition.

On eight CPUs the baseline recorded 93,618 scheduler acquisitions under a
VM lock, compared with 8,569 in the balanced build. Total queued VM waits
fell from 72,549 to 14,986. The scheduler still orders IPC routing and
blocking. Timings sum across CPUs and include probe overhead. Use the
ordinary scaling build for throughput comparisons. These counters and
timestamps are absent from that build.

## Slots and shared pages

```sh
xmake build pages-bench
XCORE_BENCH_CPU=7 build/release/pages-bench four.trace 42 > pages-4.csv
XCORE_BENCH_CPU=7 build/release/pages-bench eight.trace 97531 > pages-8.csv
```

The [first replay](structures/pages-4.csv) and [second replay](structures/pages-8.csv) use recorded
handle slot numbers to model occupancy and group shared page accesses by
object size. New traces record the offset and capacity of the selected
bank. The replay accepts these and the earlier 48-slot traces. Neither
profile carries object identities. The frame allocation
and large sparse cases are synthetic. Byte counts cover index storage and
exclude data pages.

| Workload | Previous method | Selected method | Host ns/op, previous → selected |
| --- | --- | --- | ---: |
| Handle slots | Scan | One bitmap word | 2.12 → 1.21 |
| Dense frame sequence | Word cursor | Hierarchical bitmap | 1.63 → 1.79 |
| Sparse frame sequence | Word cursor | Hierarchical bitmap | 24.21 → 3.00 |
| Alternate ends of 4 GiB | Word cursor | Hierarchical bitmap | 1088.82 → 3.48 |
| 237 shared page probes | Chunk list | Adaptive index | 2.13 → 1.46 |
| Build and drop 768 scattered pages | Chunk list | Adaptive index | 2128.38 → 114.66 |

The frame summary adds 2,080 bytes to a cursor for 1,048,576 frames.
A free list can be faster for reuse, costs about 4 MiB at this size and
gives up lowest-slot allocation. Shared objects store up to two page
addresses inline, use radix pages up to 2 GiB, and originally split hashed leaves
by a distinguishing three-bit digit for larger objects. The parallel
[sparse page design](#sparse-shared-pages) supersedes that last case.
The original split-leaf model and its replay harness are available at
`c034a0a`. Current checks cover failure during publication, concurrent
insertions and the identity of existing pages after rollback.
In the scattered case the original index needed 36,896 bytes against 7,303,200 for two-root
radix. Fixed hash tables also performed well on this distribution. The
splitting implementation bounds probe lengths without a fixed capacity
for the entire object. A failed split leaves previous mappings intact.

## Parallel snapshots

Run `XCORE_ACCEL=kvm XCORE_CPUS=4 xmake run scaling` in a release build.
One worker per CPU takes 16 snapshots of 256 resident pages. In each round
it sends a request, writes to one view, checks both views and collects the
reply. The parent measures the synchronized workload in guest TSC ticks.
The runner warms the guest, collects nine samples and checks resource
counts. Historical `kernel_peak` samples count the most overlapping kernel
page-table walks after revocation during one boot. Current releases omit
the probe. Run `XCORE_ACCEL=kvm xmake test locks/overlap` to check it in
a separate diagnostic guest. Keep those instrumented timings separate.

| Kernel | 2 workers | 4 workers | 8 workers |
| --- | ---: | ---: | ---: |
| Global transition lock, 7ebc60e | 13,935,300 | 21,709,804 | 48,675,640 |
| Per-process VM locks | 14,447,224 | 19,111,100 | 31,674,224 |
| Plus single-page local invalidation | 12,555,846 | 16,610,030 | 31,127,940 |

[Raw samples](system/scaling.csv) include the intermediate build. The original
image lacked the overlap counter. An instrumented control peaked at one
on two and four CPUs. The final variant reached 2, 4 and 8 respectively.
The host allowed QEMU on CPUs 0,2,4,6,8,10 for two and four workers, and
on all 12 logical CPUs for eight workers. Each column runs a different
amount of work. Compare rows within a column. Host scheduling affects
these results and the workload includes IPC, page copying and barriers.

### Physical frame allocation

We repeated the snapshot workload after the IPC changes in `2a5acb1`.
Each row reports the median of nine runs in guest TSC ticks. The same
QEMU settings and host CPU sets apply. The [sample file](structures/frames.csv)
also records the peak number of overlapping snapshot walks.

| Frames per band | 2 workers | 4 workers | 8 workers |
| --- | ---: | ---: | ---: |
| One global lock | 12,322,952 | 16,832,778 | 30,435,570 |
| 1 | 11,438,140 | 11,611,308 | 14,763,502 |
| 16 | 11,269,392 | 11,503,528 | 14,826,568 |
| 32 | 11,264,718 | 11,661,124 | 14,757,166 |
| 64 | 9,623,124 | 9,852,036 | 13,595,708 |
| 128 | 9,683,730 | 10,556,294 | 13,198,302 |
| 256 | 10,016,970 | 11,474,866 | 13,790,420 |
| 512 | 11,287,350 | 11,244,620 | 14,609,702 |
| 2048 | 11,101,702 | 11,231,600 | 14,491,478 |
| One global lock, repeated | 12,199,030 | 16,814,694 | 31,119,530 |
| 64, repeated | 9,620,914 | 10,345,176 | 13,654,108 |

The [historical control](../../bench/frames/frames.hpp) distributed
consecutive bands over eight independently locked bitmaps. A CPU preferred
its own arena and could draw from every other arena. The third `FrameMap`
argument sets the band size in pages. A 64-page band maps one full bitmap word to adjacent
physical frames. It gave the lowest medians on two and four CPUs. At
eight CPUs, 128 pages was about 3% faster. The repeat interleaved the
global and 64-page builds with the other experiments.

The [current allocator](../../kernel/index/frame_bands.hpp) assigns bands
of usable memory to a discovered set of arenas. Statistics sample each
arena independently and are exact at rest. Pressure checks consult the
local count first. The [ownership test](../../tests/host/ownership.cpp)
checks holes in the physical map, remote returns under contention, and
single-owner and mixed batches across 257 arenas. The [band comparison](coordination/capacity/README.md#physical-frame-bands)
includes the remaining dense return cost.

## Two independent service streams

`XCORE_ACCEL=kvm XCORE_CPUS=4 XCORE_WORKLOAD=streams xmake run scaling`
starts two client processes pinned to CPUs 0 and 1. Each completes 2,048
batches of 16 calls. One checks echo payloads, the other checks metadata
for two read-only directory queries. The parent times their joint progress
on CPU 0. Each run covers 65,536 completed calls across both services.

| Kernel | 2 vCPUs | 4 vCPUs | 8 vCPUs |
| --- | ---: | ---: | ---: |
| Notify an idle CPU immediately | 23,737,074 | 45,162,502 | 44,468,372 |
| Notify after the scheduling decision | 24,149,172 | 25,502,338 | 25,402,048 |
| Stage a submitted prefix on the stack | 19,560,112 | 20,121,506 | 21,557,236 |
| Stage in per-CPU storage | 20,062,598 | 20,517,008 | 21,024,798 |
| Experiment with two exclusive endpoint locks | 21,583,534 | 26,552,244 | 27,961,820 |
| Validate a uniform batch under one lock | 19,274,454 | 20,055,392 | 21,019,122 |
| Deliver as many requests as the receiver can take | 15,909,610 | 17,002,542 | 16,999,892 |
| Publish one completion cursor per prefix | 15,853,352 | 16,928,724 | 16,430,644 |
| Share capability checks with single submissions | 14,919,390 | 16,307,694 | 16,912,520 |

These [nine-sample medians](ipc/streams.csv) use guest TSC ticks and the same
host affinity sets as the snapshot test. The sender often parks immediately.
The local CPU can then pick the receiver. Deferring the idle wake avoids
sending a cross-CPU interrupt for work that has already been taken.
The two-vCPU result was 1.7% slower in this run. The four- and eight-vCPU
runs had idle CPUs available and saved many more interrupts.

The stack version occupied most of an extra 4 KiB page. Non-preemptible
entry lets all threads on a CPU share a 3,712-byte scratch area. The kernel
copies a wrapped prefix in at most two pieces and checks its shape before
taking the scheduler lock. Plain requests to a single destination can
share one capability check. Replies to one caller must reference distinct
slots and pass full token checks before the first completion is published.
This experiment kept mixed submissions, grants and invalid batches on
the per-entry path. See [grant transfer](#grant-transfer) for the later change.

The endpoint lock experiment branched from the per-CPU version. Dropping
and reacquiring scheduling state around a pair of exclusive endpoints
cost more than it saved in this workload. The remaining rows build on
per-CPU staging with a single routing critical section. The last two
rows are close enough that the difference could be host noise. Keeping
one permission check implementation also reduces the cost of reviewing it.

## Page-table reclamation

Run `XCORE_ACCEL=kvm XCORE_CPUS=4 XCORE_WORKLOAD=tables xmake run scaling`.
The [guest](../../user/tests/vmtest.cpp) pins one client to CPU 0. It creates,
writes, verifies and releases 512 one-page mappings, first in one leaf
table and then in 512 different tables. The sparse offset cycles through
all 512 slots. A separate loop creates and releases 32 COW snapshots of
512 populated pages, checking one byte of each snapshot without forcing
a copy. The measurements include address-space operations and traps.

The [162 samples](vm/tables.csv) cover nine iterations of each build with
two, four and eight KVM CPUs. These are median TSC ticks for the full
loops on two CPUs. Each column uses its own median.

| Build | Dense add | Dense drop | Sparse add | Sparse drop | Snapshots | Total |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Scan | 1,079,004 | 967,064 | 1,266,146 | 1,103,672 | 713,510 | 5,127,280 |
| Counts | 1,082,012 | 859,928 | 1,257,058 | 902,840 | 757,940 | 4,854,676 |
| Path | 1,090,108 | 858,864 | 1,277,920 | 898,668 | 660,522 | 4,789,346 |
| Local | 1,073,714 | 312,882 | 1,247,660 | 879,738 | 651,414 | 4,163,118 |
| Batched | 1,080,310 | 304,818 | 1,268,568 | 885,734 | 648,720 | 4,182,726 |
| Checked | 1,092,348 | 301,172 | 1,270,516 | 882,070 | 655,224 | 4,194,960 |

The scan control at `d097a52` walked the path again and searched up to
512 entries at each level to decide which tables were empty. The counts
build keeps the number of nonzero children in bits 52–61 of the incoming
non-leaf entry. See the [Intel SDM, volume 3A, tables 4-14, 4-16 and 4-18](https://www.intel.la/content/dam/www/public/us/en/documents/manuals/64-ia-32-architectures-software-developer-vol-3a-part-1-manual.pdf#page=128)
for the ignored bits in four-level paging. Protected, non-present leaves
still occupy their slots.

The extra bookkeeping slowed snapshots. The path build reuses the
destination walk up to the next 2 MiB boundary. Local adds single-page
invalidation when the leaf table survives and only the calling CPU holds
the address space. That build still drained residency when reclaiming a table or
changing a remote translation. The next experiment replaces that barrier. Batching count updates during snapshots saved
little and complicated failure handling. The [selected implementation](../../kernel/vm/tables.cpp)
uses local invalidation with immediate updates and checked arithmetic.
Its four- and eight-CPU totals were 4,225,908 and 4,265,132 ticks, compared
with 5,169,948 and 5,142,278 for the scan. This workload measures a single
client under different topologies. See the parallel workloads above for
contention.

## Translation invalidation

Run `XCORE_ACCEL=kvm XCORE_CPUS=8 XCORE_WORKLOAD=shoot xmake run scaling`.
Change the workload to `sweep` to compare lengths or to `parallel` to
measure independent address spaces. Each boot warms up once and runs the
workload nine more times. The tables report column medians of the nine
runs, in guest TSC ticks. Every percentile is calculated inside the guest.
The host CPU sets were 0,2,4,6,8,10 for two and four CPUs and 0–11 for
eight CPUs. Scheduling and the use of SMT affect the tails.

### A page shared by all CPUs

`vmparallel shoot` checks COW publication as multiple writers fault on one
page, remaps 20 lengths at the same address and attempts a remote store
after a permission downgrade. It then measures 256 single-page write
revocations after 16 warmups. Every CPU has touched the page. A real
process can have a smaller resident set.

| Kernel | Two CPUs p50 / p99 | Four CPUs p50 / p99 | Eight CPUs p50 / p99 |
| --- | ---: | ---: | ---: |
| Evict residents, `d195a8d` | 6,548 / 6,866 | 13,810 / 19,614 | 27,764 / 32,938 |
| Directed invalidation per peer | 5,124 / 5,440 | 12,312 / 16,294 | 26,644 / 31,952 |
| One APIC command for all peers | 5,170 / 5,306 | 6,136 / 6,298 | 7,710 / 8,182 |
| Selected | 4,988 / 5,168 | 6,232 / 11,928 | 7,016 / 7,450 |
| Selected, repeat boot | 5,046 / 5,190 | 6,164 / 9,080 | 7,334 / 8,458 |

The [single-page data](vm/shootdown.csv) also cover deferred retirement,
per-CPU counters and the compact IPI path. The shorthand applies only
when the target set is exactly all other online CPUs. A subset uses
directed messages. The compact path skips writing a destination field
that the APIC ignores and handles evictions on the VM interrupt vector.
The four-CPU p99 varied and was lowest in the earlier shorthand build.

### Refill costs and snapshots

`vmparallel sweep` runs 16 warmups and 128 samples at each size. The
writer measures the operation itself. The readers column ends after all
participants have verified a peer's data and crossed a barrier. Snapshot
readers check both views. The last column sums the reader intervals across
all ten cases. The [full sweep](vm/invalidation.csv) includes all sizes and
topologies. These are the eight-CPU medians.

| Variant | Protect 64 writer p50 | Protect 64 readers p50 / p99 | Snapshot 32 readers p50 | Total |
| --- | ---: | ---: | ---: | ---: |
| Batched | 8,124 | 98,522 / 108,474 | 35,892 | 44,682,038 |
| Compact IPI | 8,016 | 98,858 / 108,546 | 15,576 | 39,229,302 |
| Retain A/D bits | 7,810 | 11,080 / 12,048 | 15,214 | 13,660,422 |
| Preset A/D bits | 7,560 | 10,716 / 11,676 | 14,936 | 13,372,804 |
| Retain and publish after sharing | 7,562 | 10,782 / 11,962 | 11,018 | 12,231,236 |
| Publish, up to four INVLPGs | 7,534 | 10,768 / 11,688 | 11,078 | 11,765,886 |
| Publish, always reload CR3 | 8,470 | 11,460 / 12,634 | 11,678 | 12,623,726 |
| Selected | 7,490 | 10,586 / 12,126 | 11,046 | 11,914,944 |
| Selected, repeat boot | 8,436 | 11,506 / 13,348 | 11,802 | 12,610,148 |

Changing only permissions had cleared the accessed and dirty bits. The
first readers then incurred page-table writes. Preserving those bits
eliminated most of the cost. Presetting them also helped first touches
in the [parallel COW workload](vm/vm-cow.csv). On eight CPUs its median
fell from 12,475,844 ticks with compact IPIs to 9,174,706 with preset
bits. The selected build sets accessed on present entries and dirty on
writable leaves, publishes after sharing, and invalidates up to four
pages individually. It took 9,331,460 ticks and 9,317,194 on repeat.

Four pages is a measured compromise. At eight CPUs, going from a
15-page limit to four reduced the 15-page reader p50 from 10,888 to
8,934. Always reloading increased the single-page reader p50 from
8,080 to 9,152 in that comparison. The reload variant had a small total
advantage on two CPUs. Recheck the cutoff when changing the APIC, PCID
or paging policy.

## Frame ownership and typed pools

The [frame runner](../../bench/frames.cpp) exercises five historical
models, the striped bitmap, two atomic bitmaps and two caches. All use 64-frame
bands and eight arenas. The caches give each CPU one hot bitmap word of
32 or 64 frames and share the backing lists. Remote steals synchronize
with rotations. The atomic variants use leaf updates to transfer ownership
and repair search hints eagerly or lazily.

```sh
xmake build frames-bench
xmake test frames-bench/frames
build/release/frames-bench bench 42 > frames-42.csv
```

Repeat with 17 and 93. The [host samples](structures/frame-ownership.csv) used
Clang with C++26 and `-O2`. The worker set prefers distinct physical
cores. Each candidate runs once to warm up and nine times in randomized
order. Numbers are median elapsed nanoseconds per operation across all
eight workers, taking a median per seed and then across seeds. The
barrier control is reported separately in the CSV. Copy and zero include
data movement in the allocation phase.

| Workload | Ticket | Eager | Lazy | Cache 32 | Cache 64 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Local | 2.33 | 3.89 | 3.68 | 2.38 | 2.21 |
| Cross-CPU return | 2.34 | 3.91 | 3.89 | 2.61 | 2.58 |
| One preferred arena | 140.84 | 47.71 | 45.61 | 140.62 | 136.90 |
| Repeated immediate returns | 141.46 | 45.81 | 44.01 | 171.22 | 167.63 |
| Exhaustion | 120.77 | 126.97 | 121.80 | 131.09 | 130.77 |
| Zero | 14.39 | 15.17 | 15.17 | 13.50 | 12.56 |
| Copy | 25.24 | 25.91 | 25.97 | 24.35 | 23.78 |

The [guest trials](structures/frame-guests.csv) replaced only the physical frame
map and passed the CPU number to cache returns, with no owner during boot.
They ran KVM with the CPU sets above, first in the order shown and again
in reverse order. Each cell is the median of 18 guest elapsed times in
TSC ticks. `parallel` runs one COW worker per CPU. `tables` has a single
client. `aliases` uses separate address spaces to access the same objects.

| Candidate | Parallel 2 | Parallel 4 | Parallel 8 | Tables 8 | Aliases 8 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ticket | 7,010,700 | 7,047,852 | 9,341,267 | 3,366,558 | 10,495,387 |
| Eager | 6,961,145 | 7,156,490 | 9,462,268 | 3,408,914 | 10,619,161 |
| Lazy | 6,935,883 | 7,146,266 | 9,386,063 | 3,364,646 | 10,566,708 |
| Cache 32 | 6,916,157 | 7,949,609 | 9,295,534 | 3,413,861 | 10,550,792 |
| Cache 64 | 6,884,655 | 7,041,678 | 9,485,413 | 3,393,743 | 10,266,462 |

The shared-arena synthetic workload favors atomic leaves. In the guest
the existing arena selection usually prevents that contention. The
cache-32 four-CPU result includes a slow first boot. The experiment kept
the striped ticket locks. No challenger consistently improved the guest
workloads, and the caches complicated pressure accounting and remote reuse.

Typed pools showed much more contention. They now choose one non-full
slab list per CPU. A cross-CPU release follows the owner stored in the
slab. Growth happens outside its lock. Empty slabs release their frame
immediately. Under allocation failure a CPU can borrow a free slot from
any arena. The host ownership test covers simultaneous local allocation,
remote release, and recovery with a zero allocation budget.

## Shared mappings

```sh
XCORE_ACCEL=kvm XCORE_CPUS=8 XCORE_WORKLOAD=aliases xmake run scaling
XCORE_ACCEL=kvm XCORE_CPUS=8 XCORE_WORKLOAD=aliases xmake run locks
```

[Aliases](../../user/bench/vm/aliases.cpp) forks a process per CPU. Each process
creates and drops 768 one-page mappings. The first pass faults 384 new
offsets across tiny, direct, radix and sparse objects. The second revisits
them, including old keys after the original index split a leaf. Processes check initial
zeros and observe each other's writes on separate cache lines. The elapsed
column includes synchronization. The [timing file](vm/aliases.csv) includes
nine iterations per build with two, four and eight CPUs. These are
eight-CPU medians of guest TSC ticks.

| Build | Elapsed | Map p99 | Unmap p99 | Radix first p99 | Radix resident p99 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Global typed pools | 10,347,736 | 4,934 | 5,300 | 5,634 | 4,570 |
| Per-CPU typed pools | 7,840,026 | 3,680 | 1,572 | 5,816 | 4,526 |
| Per-process handle reads | 6,331,086 | 1,366 | 1,444 | 5,508 | 4,536 |
| Published slots and 32 retries | 5,982,020 | 1,306 | 1,418 | 4,098 | 1,440 |
| Also cache last sparse key | 5,530,170 | 1,254 | 1,488 | 4,058 | 1,526 |
| Private area pools | 5,277,278 | 1,172 | 1,224 | 3,794 | 1,446 |

Independent address spaces pin the same object when mapping. A resident
frame cannot disappear until the last reference is gone. Normal readers
can acquire a published radix slot without a lock. During the first fault,
a competing reader checks for a published page up to 32 times while the
writer is busy, then joins the ticket queue. The sweep includes 4, 8, 16,
32 and 64 retries, an immediate try-lock variant, and a last-page cache
on all objects. For sparse pages only, readers use a single packed key
and frame. A cache miss enters the locked tree because splitting can
rewrite an existing node. The workload favors the last-page cache because
peers visit the same offsets. Independent offsets can still contend.

Area records belong to exactly one address space. Its existing VM lock
protects a private slab list. This avoids allocating a slab every time a
migrated thread creates a temporary mapping on a CPU with no prior slab.
The separate [lock profile](vm/alias-locks.csv) covers boot, three workload
runs and shutdown. At eight CPUs, queued pool acquisitions went from
34,393 to zero, queued region acquisitions from 16,138 to 2,483, and
scheduler acquisitions from 19,986 to 1,553. The initial two builds had
no separate handle lock. Their retired ready-lock column contained zeros.

## Local IPC admission

`channels` runs a client and a server on each CPU with one private endpoint
per pair. Each client verifies backpressure before timing 256 batches of 16
requests. Servers reply in reverse order. Clients check every cookie. Rates
use completed calls per **billion guest TSC ticks**. Latencies cover a whole
batch, including the user loop. The host has six physical cores and SMT.
As with the other guest comparisons, these are medians over nine runs at
each CPU count. The [raw samples](ipc/admission.csv) include all attempts.

| Admission policy | 2 CPU rate | 4 CPU rate | 8 CPU rate | 8 CPU p99 |
| --- | ---: | ---: | ---: | ---: |
| Ordered delivery | 4,628,839 | 3,944,140 | 3,340,208 | 48,064 |
| Gate only | 4,575,549 | 3,918,079 | 3,366,066 | 48,620 |
| One attempt | 4,937,622 | 4,150,685 | 3,037,704 | 52,720 |
| Up to 8 | 4,925,219 | 4,015,922 | 3,367,260 | 57,628 |
| Up to 32 | 4,630,529 | 5,342,404 | 3,645,148 | 67,120 |
| Up to 128 | 4,944,835 | 9,584,044 | 11,489,215 | 20,574 |
| Up to 512 | 4,947,439 | 9,620,556 | 11,915,038 | 14,270 |

An exclusive operation can send every arriving client into the ticket
queue. Each queued operation closes admission again. Briefly retrying
a closed gate breaks this feedback loop. Use a 512-attempt ceiling here.
An ineligible pair falls back immediately after admission. The next
experiment extends this to remote destinations and multiple clients.

## Cross-CPU posting and parking

`channels cross` shifts every server one CPU ahead of its client. The
same cookies, reverse replies, quotas and batch widths apply. Use the
optional `XCORE_VCPU_MAP` to pin each KVM vCPU after boot. It takes one
distinct, allowed host CPU number for each guest CPU in order. Only
the QEMU child's vCPU threads change affinity. The test driver uses
Linux procfs and expects QEMU thread names such as `CPU 0/KVM`.

```sh
XCORE_ACCEL=kvm XCORE_CPUS=4 XCORE_VCPU_MAP=0,2,4,6 XCORE_WORKLOAD=cross xmake run scaling
XCORE_ACCEL=kvm XCORE_CPUS=4 XCORE_VCPU_MAP=0,2,4,6 XCORE_WORKLOAD=cross xmake run locks
```

The [702 observations](scheduler/parking.csv) use the first 2, 4 or 8 entries of
`0,2,4,6,8,10,1,3` on this six-core host. vCPUs 6 and 7 share physical
cores with vCPUs 0 and 1. Each configuration has nine measured trials
per boot. The three-boot rows below pool all 27 observations per CPU
count. Rates and batch p99 are separate medians, in the same units as
[local admission](#local-ipc-admission).

| Policy | Boots | 2 CPU rate | 4 CPU rate | 8 CPU rate | 8 CPU p99 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ordered delivery | 1 | 872,859 | 1,447,762 | 1,560,890 | 112,608 |
| Remote post, immediate park | 1 | 1,280,939 | 2,310,734 | 4,580,156 | 36,642 |
| Poll up to 128 | 3 | 2,290,661 | 2,703,059 | 6,227,346 | 34,362 |
| **Poll up to 256** | 3 | **2,314,349** | **4,557,904** | **6,664,947** | **26,858** |
| Poll up to 512 | 3 | 1,509,623 | 2,946,558 | 6,590,843 | 28,086 |
| Poll up to 1,024 | 1 | 2,299,098 | 4,440,905 | 6,679,367 | 26,422 |
| Read idle hint first | 3 | 2,329,439 | 4,046,733 | 6,655,598 | 27,030 |
| CPU load deltas and idle hint | 3 | 2,307,236 | 4,572,204 | 6,578,218 | 27,628 |
| CPU load deltas and separate park flags | 3 | 2,326,656 | 4,539,874 | 6,630,632 | 28,642 |

In the initial IPC experiment polling runs only when an exchange leaves no runnable local thread.
The counter limits checks of the post bitmap, with a PAUSE between
checks. The 256-check version gives consistently good rates across CPU
counts. A longer loop spends more time with interrupts masked when a
peer is late. Timing varies with the relative progress of the pairs,
even with fixed host affinities. The alternate layouts use the same
256 checks. Delta rows shift the cost of obtaining exact CPU loads to
placement. The hint versions require stronger ordering between posting
and the final drain. This study kept the simple counts and unconditional atomic idle-bit
operations. The later [word wait study](#placement-and-private-waits)
revisited the count layout under a different load.

## Shared service contention

`contend` uses one echo thread for all clients. Each client has its own
ring and pins itself to one CPU. Its timed IPC phase submits 128 batches
per CPU, with 16 messages each. The [fan-in trials](ipc/fan-in.csv) cover
21 builds at the same vCPU mapping as the parking comparison. The table
gives the median of nine batch p99 values in guest ticks. One service
thread still processes every message.

| Receive and submit path | Two CPUs | Four CPUs | Eight CPUs |
| --- | ---: | ---: | ---: |
| Ordered | 23,788 | 51,924 | 92,272 |
| Direct handoff only | 27,436 | 41,198 | 86,988 |
| Queued batches, try a ticket | 18,222 | 42,158 | 84,526 |
| Source first, 16 attempts | 22,576 | 46,616 | 85,096 |
| Server first, 32 attempts | 19,002 | 42,002 | 88,336 |
| Server first, isolated claim line | 16,406 | 36,054 | 86,572 |
| With path counters | 19,890 | 42,534 | 84,094 |

`source-N` and `server-N` label the first process claimed and the limit
on failed attempts. `isolated` moves the mailbox and assignment count
off the claim's line. `delayN` adds N pauses between attempts. The
selected layout uses 32 attempts, one pause and an isolated line. Beyond
that point the caller leaves local admission and joins the control queue.
In the counted build the eight-CPU IPC phase took 9,951,054 ticks for
16,384 calls, down from 11,510,430. Prioritize a bounded retry budget
over a small gain on one topology.

The [separate profiles](ipc/ipc-locks.csv) count boot, three runs and
shutdown. Ordered and immediate-park builds used a host CPU mask.
Ticket and claimed builds used individual vCPU affinities. Each number
below is a count over one eight-CPU profile, so it includes unrelated
work such as server startup, word waits and reaping.

| Workload | Ordered scheduler queued | Claimed scheduler queued | Process claim misses |
| --- | ---: | ---: | ---: |
| Same CPU | 12,913 | 249 | 0 |
| Across CPUs | 19,113 | 364 | 0 |
| Shared echo, yields and waits | 7,656 | 10 | 58,052 |

A miss can be a read of an already busy claim. It costs a retry and
does not reserve a place in a queue. Instrumentation extends claim hold
times. The uninstrumented timing results above include the cost of retries.
The earlier ordered kernel had no process claims, so its missing nested
claim counts appear as zero.

## Local deadlines

Run `XCORE_ACCEL=kvm XCORE_WORKLOAD=deadlines XCORE_CPUS=8 xmake run scaling`.
Each CPU runs a busy thread and a timed thread. The timed threads sleep
12 times and wait on an empty completion ring 12 times. They change
affinity midway and return home. Each sample checks 1, 5 and 6 ms waits
against the guest clock. No early completion is allowed.

The [timing runs](scheduler/timers.csv) report total TSC and excess delay in
guest milliseconds. The [lock profiles](scheduler/timer-locks.csv) include boot,
three runs and shutdown. Each row below is one eight-CPU profile.

| Policy | Scheduler acquisitions | Queued | Mailbox claim misses |
| --- | ---: | ---: | ---: |
| Ordered arm and expiry, timebase | 1,419 | 711 | 11 |
| Local expiry, expiry | 1,253 | 623 | 391 |
| Local arm and expiry, localtime | 1,179 | 579 | 306 |
| Bounded cooperative retries, timecoop | 638 | 37 | 11,182 |
| Separate plain sleep from IPC, atomtime | 564 | 37 | 3,277 |
| Count assignments only at stop, owntime | 570 | 33 | 2,878 |

A failed claim is a nonblocking retry. The last policy also removes a
shared write on each suspension and resumption. Retain it for the lower
contention. The five-millisecond clock and the relative phase of the
local APIC timers dominate elapsed time. Median p99 excess at eight CPUs
was 9 ms for both timebase and owntime. In the repeated runs (suffix
`r`) it was 9 and 10 ms respectively. These measurements do not
establish a latency improvement.

## Ticket counter wrap

A CPU can pause between reading a serving number and claiming an issue
number. After a full counter cycle an equal issue number alone no longer
proves that the lock is free. Compare and acquire both numbers with one
64-bit CAS wherever `try_lock` is available. Advancing the owner is then
a read-modify-write. Blocking-only locks on regions, slabs and free
frames keep two counters and release with a single store.

[Repeated KVM measurements](system/ticket-locks.csv) use two runs in opposite
orders. Each workload has 18 timing samples per policy and CPU count.
The split column is the old conditional acquisition. Packed uses one
word everywhere. Mixed uses it for conditional acquisition only. The
table gives median elapsed TSC at eight CPUs.

| Workload | Split | Packed | Mixed |
| --- | ---: | ---: | ---: |
| Local channels | 2,798,710 | 2,815,632 | 2,771,443 |
| Cross-CPU channels | 4,990,250 | 5,049,439 | 4,996,833 |
| Shared echo, yields and waits | 13,157,242 | 13,195,442 | 13,285,788 |
| Mapped aliases | 5,408,834 | 5,520,677 | 5,617,421 |
| Parallel snapshots | 9,154,685 | 9,349,734 | 9,374,071 |
| Page tables | 3,372,541 | 3,502,099 | 3,446,688 |

Mixed avoids an extra atomic operation on each physical allocation.
It improved the page table samples at all three CPU counts relative
to packing every lock. Other differences were small or variable. Keep
the conditional acquisition check despite the residual cost. The
[host test](../../tests/host/local.cpp) queues a real contender across both
counter boundaries and checks concurrent conditional and ordinary entry.

## Address waits

Two workloads separate the cost of blocking from the opportunity to
avoid it. Use `XCORE_WORKLOAD=relays` or `XCORE_WORKLOAD=contend` with
`xmake run scaling` for timings and `xmake run locks` for the independent
contention profiles. Use the [vCPU mapping](#cross-cpu-posting-and-parking) for repeats.

In [relays](../../user/bench/sched/relays.cpp) each vCPU runs its own process.
Adjacent pairs pass a token 256 times around a ring. With an odd number
of CPUs, the last ring has three members. Each receiver first exercises
expiry on its own word. In the measured phase, every receive must block
and every sender must wake a process sleeping at a different virtual
address. A sender that arrived too early retries. The ring leader times
a full circuit, including retries. Latencies are TSC ticks.

### From ordered delivery to a local handoff

The [raw relay data](scheduler/relays.csv) and [private handoffs](scheduler/private-waits.csv)
use nine timed runs per row and CPU count, after a warmup. The table
shows separate medians of elapsed time and the per-run circuit p99.
Every column below uses eight CPUs.

| Policy | Relay elapsed | Relay p99 | Private phase elapsed |
| --- | ---: | ---: | ---: |
| Ordered scheduler | 16,352,356 | 85,626 | 2,190,242 |
| Word bucket, immediate park | 15,378,656 | 78,612 | 3,006,178 |
| Poll after blocking | 5,232,100 | 32,052 | 2,747,280 |
| Cooperate up to 16 VM wait iterations | 5,330,682 | 28,480 | 3,047,764 |
| Cooperate until acquisition | 4,003,560 | 27,118 | 1,098,656 |
| Also align the VM away from its lock | 4,767,042 | 26,330 | 1,049,360 |
| Four cached translations, original alignment | 4,767,376 | 24,170 | 2,117,828 |
| Keep residency during the poll | 2,905,808 | 18,658 | 970,940 |
| Sender accounting and eight private probes | 3,221,174 | 14,560 | 206,062 |

The [lock profiles](scheduler/word-locks.csv) include boot, three runs and shutdown.
With eight CPUs, the number of queued scheduler tickets during relays
fell from 8,621 to 75. VM lock acquisitions fell from 19,466 to 917.
The selected implementation also took 12,520 word claims and encountered
733 busy claims. The private workload queued 170 VM tickets, down from
7,633. Cooperation services shootdown requests while queued. Keeping
residency can avoid a root switch if the next post is for the same space.

### Placement and private waits

The placement experiment compares a shared count array, cache-line
separation per destination and per-sender contributions. The idle-hint
variant reads the idle mask before attempting to clear a bit and uses
sequentially consistent posting, parking and final observation.
Two boots in different orders are marked by the optional `-repeat`
suffix. [IPC batches](ipc/placement.csv) serve as a control. At eight CPUs
the two per-sender runs gave private p99 values of 3,604 and 3,588 ticks,
compared with 3,998 and 4,000 for the shared array. Aggregation moves
to infrequent placement decisions. The idle hint gave inconsistent
results on relays. Retain the unconditional parking interlock.

[Seven private polling budgets](scheduler/priv-spin.csv) test the opportunity to
avoid a block. In `contend` each participant makes 256 wake attempts.
The value may already have changed. The `awakened` field counts the
attempts that actually found a waiting partner. With eight CPUs and
no probes the median was 1,753 out of 2,048. Eight probes brought it
down to 8, and p99 fell from 4,526 to 900 ticks. Sixteen and 32 probes
gave 894 and 928 ticks. Limit this optimization to a cached private
page with no other local work ready. Use relays to assess the actual
suspension and wake cost.

## Interrupt destinations

Use `XCORE_ACCEL=kvm XCORE_CPUS=8 XCORE_WORKLOAD=targets xmake run scaling`.
For each target count, [the guest](../../user/bench/vm/targets.cpp) warms 16 rounds,
then revokes and restores write access 128 times on a shared root. Time
only the downgrade. The IPI and acknowledgement counts include restoration.
Each unrelated CPU runs a separate process. For each downgrade it reports
the largest TSC interval between checks after 128 dependent additions.
That interval includes timer, host and synchronization noise.

The [records](vm/multicast.csv) contain nine samples for each topology and
target set. The four prototypes cover four, six and eight CPUs. Selected
covers every CPU count from two through eight. The table shows medians
of the p99 values with eight CPUs and six targets. Each trial has one
observer on an unrelated CPU.

| Destination policy | Writer p99 | Observer gap p99 |
| --- | ---: | ---: |
| Individual physical IDs, vmprior | 23,836 | 388 |
| Broadcast for two or more targets | 6,526 | 2,474 |
| Logical mask including the full set, flat | 7,008 | 234 |
| Logical mask for subsets, logical | 6,932 | 228 |
| Selected, repeated | 6,960 | 238 |

Use a logical mask for subsets and the APIC shorthand for all peers.
This keeps one command per nonempty target set and avoids interrupting
unrelated CPUs. In the selected six-target trial, the median was 256
commands and 1,536 target acknowledgements or departures. The check
validates those totals separately in every sample. The mask uses the
[flat logical model](https://cdrdv2-public.intel.com/835754/253668-sdm-vol-3a.pdf#page=415)
for up to eight xAPIC destinations.

## Unchanged translations

`XCORE_WORKLOAD=unchanged` runs `vmparallel unchanged`. All CPUs keep
the same root resident. After 16 warmup rounds the writer repeats three
operations 128 times each. Readers inspect the live mappings between
steps. The writer measures only the calls listed below. Reserving a new
range and dropping the last snapshot are outside the timing window.
The table gives median per-run p99 TSC at eight CPUs.

| Operation | Previous | Check changes | Previous notifications per run | After |
| --- | ---: | ---: | --- | ---: |
| Protect a read-only page as read-only | 7,118 | 388 | 128 batches | 0 |
| Snapshot a page with an existing COW view | 7,424 | 858 | 128 batches | 0 |
| Unmap 128 untouched pages | 10,070 | 636 | 128 drains | 0 |

See the [54 samples](vm/unchanged.csv) and [270 control measurements](vm/change-control.csv).
Median total time for all 384 calls on eight CPUs changed from 2,980,364
to 223,260. These savings apply when there is no permission to revoke.
The ordinary shootdown workload still changes permissions. Its median
elapsed time was 1,776,744 before and 1,807,636 after. The runtime now
reports full-root evictions of remote residents in `tlb_drains` separately
from invalidation commands with per-target acknowledgements.

The [host checks](../../tests/host/ownership.cpp) independently assert no
notifications for unchanged mappings. They also force a failed snapshot
across a page-table boundary. It must invalidate precisely the leaf
already downgraded before rollback can release the partial view.

### Sparse shared pages

Run `XCORE_ACCEL=kvm XCORE_CPUS=8 XCORE_WORKLOAD=sparse xmake run scaling`.
Repeat with `stride` and `aliases`, then replace `scaling` with `locks` for
the instrumented builds. Each process in [sparse](../../user/bench/vm/sparse.cpp)
pins itself, faults 256 distinct pages in a 32 TiB object and checks every
word for zero. A different process remaps these keys in another order,
checks the producer's marks and returns a receipt. The producer remaps one
hot key 256 times. Each load needs a new translation. The immediate second
load measures the cost of a hit. `sparse stride` places keys 2 MiB apart
so the same low nine bits occur in every page number.

The [eight-CPU trials](vm/sparse-trials.csv) separate these design choices.

- `single` and `cache` store one or several recently used keys above the
  original tree. More slots help repeated accesses. First faults still queue.
- `partition` uses a table of permanent home slots, four recent keys per
  partition and a tree of mutable leaves behind them. Selecting a partition
  by low bits alone raised stride first-fault p99 to 11,564. Mixing both
  halves of a multiplicative hash distributes the same offsets.
- `append` leaves every published key in place. `bitmap` and `hint` also
  use one 64-bit membership filter per inline bucket. `hint` repeats the
  test across different branch widths. `stage` moves data-page allocation
  outside the partition lock. With eight partitions and 32 rechecks it
  reduced scattered first-fault p99 from 3,162 to 2,910 but increased the
  corresponding same-page p99 from 4,160 to 4,940 on `aliases`.
- `entries` counts cached keys for the original tree and inline capacity
  per partition for the others. `bits` is the branching digit width.
  `rechecks` bounds retries before joining the writer queue. A blank
  remap column means the alias workload had no separate handoff phase.

The [host experiments](structures/sparse-host.csv) vary the filter size. The second
number in `p16x12d1` is inline capacity and the last is branch width.
The [final replay](structures/published-host.csv) includes the selected 16-way layout
with binary overflow. It used 196 KiB for 4,096 clustered pages. Four-way
overflow used 324 KiB and reduced lookup time from 9.79 to 7.99 ns. The
original single-writer index needed 292 KiB and 6.07 ns without concurrent
readers. For 768 scattered pages the new directory used 68 KiB against
36 KiB for the original. Metadata includes the index and excludes data
frames. These trade-offs favor the parallel remap path and cap the number
of new metadata frames per fault at one.

The [two–eight CPU samples](vm/sparse.csv) and [same-page control](vm/sparse-alias.csv)
compare the previous kernel with the selected index. Each value below is
the median across nine runs on eight vCPUs. Event costs are TSC ticks.

| Workload | Elapsed | First fault p99 | Remap p99 | Hot p99 |
| --- | ---: | ---: | ---: | ---: |
| Scattered | 4,096,332 → 3,126,310 | 12,860 → 2,644 | 3,274 → 1,694 | 3,152 → 1,504 |
| 2 MiB stride | 4,382,528 → 3,298,690 | 13,028 → 2,708 | 3,820 → 1,786 | 3,560 → 1,622 |
| Same page | 5,510,082 → 5,455,192 | 4,918 → 4,116 | — | 3,446 → 1,562 |

In the [lock build](vm/sparse-locks.csv), region acquisitions queued 9,559
and 83 times respectively on the scattered workload. For the same-page
control they queued 2,991 and 2,305 times. Counts include boot and three
runs. At two CPUs a first pass showed a 5.6% elapsed regression. Across
[four more boots per kernel](vm/sparse-dual.csv), alternating the order,
the medians were 2,103,501 and 2,105,486 ticks. First-fault p99 still
rose from 1,846 to 2,206. The advantage grows with writer concurrency.

### Returning physical frames

Run `XCORE_ACCEL=kvm XCORE_CPUS=8 XCORE_WORKLOAD=reclaim xmake run scaling`
and repeat with `locks`. The shell command is `parallel reclaim`.
One pinned process per CPU repeats each case 64 times. Each checks zero
on reuse and validates a unique mark at both ends of every page before a
rendezvous. Only the unmap enters the latency samples. Total elapsed time
also covers faults, affinity changes and synchronization.

- **Short** detaches 64 private pages. A batch can also retain six ancestors.
- **Dense** returns 256 private pages allocated on the current CPU.
- **Mixed** faults even pages, moves to the next CPU and faults odd pages.
- **Shared** drops the last mapping of a 256-page shared object. The
  handle has already been closed.

[Unmap measurements](vm/reclaim.csv) and [parallel snapshot controls](vm/reclaim-parallel.csv)
cover nine iterations at each CPU count. The table shows median per-run p99
TSC ticks before and after batching.

| vCPUs | Short | Dense | Mixed | Shared |
| ---: | ---: | ---: | ---: | ---: |
| 2 | 3,626 → 2,732 | 15,958 → 6,560 | 71,806 → 8,606 | 11,792 → 8,280 |
| 4 | 4,572 → 3,026 | 11,034 → 7,254 | 57,910 → 9,126 | 15,986 → 9,180 |
| 8 | 6,146 → 4,186 | 19,596 → 11,734 | 72,536 → 13,910 | 23,096 → 14,618 |

The [separate lock build](vm/reclaim-locks.csv) counted 2,571,591 frame lock
acquisitions and 133,712 queued turns in three eight-CPU rounds including
boot. The final design recorded 1,319,540 and 2,180. Most of the remaining
acquisitions are allocations. Including all the work between releases,
median eight-CPU elapsed time fell from 101,648,522 to 97,750,168 ticks.
The COW and echo workload changed from 9,115,342 to 9,040,958.

The initial `private` experiment batches only private pages and table
teardown. The subsequent trials also batch shared page destruction.
`runs` groups consecutive returns to one arena. `words` accumulates a
word of the physical free bitmap per owner. `positions` groups positions in
the input with a temporary mask per owner. The `last` variants use an
acquire load to recognize a reference with no possible competing owner.
The remaining trials keep that optimization. `direct` skips grouping on
single-arena batches and otherwise uses position masks. `hybrid-word`
uses word grouping on the mixed path. Numeric suffixes give the batch
size for already retired translations. The selected repeat uses 64.

Runs left the mixed p99 at 67,154 ticks on eight CPUs even after optimizing
the last reference. Word merging made that case faster, but increased dense
p99 to 17,668. The hybrid using word merging worked well on eight CPUs and
cost more on the two-CPU mixed case. Position masks with the single-arena
shortcut improved all four cases across the tested range.

## Memory handles and grants

Run the [scaling driver](../../bench/scaling.cpp) and the [lock driver](../../bench/locks.cpp)
separately. Use the first two, four or eight host CPUs from the
[vCPU map](#cross-cpu-posting-and-parking). Repeat with `siblings`, `grants`, `cross` and `channels`.

```sh
XCORE_ACCEL=kvm XCORE_CPUS=4 XCORE_VCPU_MAP=0,2,4,6 XCORE_WORKLOAD=handles xmake run scaling
XCORE_ACCEL=kvm XCORE_CPUS=4 XCORE_VCPU_MAP=0,2,4,6 XCORE_WORKLOAD=handles xmake run locks
```

[Handles](../../user/bench/vm/parallel.cpp) pins a separate process to each CPU.
Each process creates 16 private handles to one-, two- and three-page shared
objects, checks authority and stale generations, then closes the handles in
a permuted order. Repeat 128 times without touching the data pages. The
guest times individual creates and closes. Overall elapsed time includes
checks and synchronization.

`siblings` puts the workers in the same process. Each holds four handles
at once and repeats 512 times. Both tests measure 2,048 creates and closes
per worker. Compare kernels within one workload. The number of generation
checks and the amount of shared state differ between the two workloads.

[Grants](../../user/bench/ipc/channels.cpp) adds a read-only region to every request
in the cross-CPU channel test. Each server inspects and closes every grant.
It maps one per batch and verifies the data. During warmup it also checks
that write access is denied. An early direct delivery can precede the
queued suffix. Receiving the full batch can therefore take several entries.
The measured loop covers 256 batches of 16 requests per client. Compare
the whole exchange with `cross` cautiously. It includes server-side mapping
and validation costs as well as the transfer itself.

The `recovered` rows are the original KVM observations from kernel `7b8ea7c`
with these workloads. The original host affinity was not recorded in the
transcripts. Each cell gives the median of nine per-run values after one
warmup. Latencies are guest TSC ticks. Rates are completed RPCs per billion
guest TSC ticks.

| vCPUs | Create p99 | Close p99 | Grants rate | Grants batch p99 | Cross rate |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 710 | 724 | 748,175 | 48,858 | 1,474,590 |
| 4 | 2,760 | 2,788 | 788,729 | 92,366 | 4,357,905 |
| 8 | 6,184 | 6,266 | 797,479 | 197,024 | 6,551,825 |

The [handle runs](capability/handles.csv) and [channel runs](capability/channels.csv)
check process, thread, free page, region, handle and outstanding request
counts against the warmed guest. The [lock profiles](capability/locks.csv)
include boot, three runs and shutdown. At eight CPUs, 98,371 of 98,701
scheduler acquisitions queued during handles, while none of the 107,636
table acquisitions queued. Grants queued 105,451 of 105,977 scheduler
acquisitions. The measurements motivate separating independent handle
changes from process lifecycle operations.

### Handle ownership

All runs below use KVM with the fixed host map. The first series adds one
change at a time. These are medians of nine runs on eight vCPUs. Lock
counts come from a separate boot of the instrumented kernel.

| Independent processes | Elapsed ticks | Create p99 | Close p99 | Queued scheduler locks |
| --- | ---: | ---: | ---: | ---: |
| `ordered` at 1f204c7 | 20,230,254 | 6,172 | 6,304 | 98,351 |
| `table` admit independent edits | 3,907,806 | 1,492 | 1,306 | 53 |
| `delta` count handles on each CPU | 2,918,864 | 1,024 | 854 | 40 |
| `shard` count regions by arena | 2,363,896 | 852 | 524 | 47 |
| `bypass` skip the VM lock on create and close | 2,134,828 | 800 | 442 | 56 |
| `transfer` transfer the initial reference and release sole owners locally | 2,002,158 | 756 | 412 | 59 |

The next series added the sibling workload. The `control` kernel is
`ordered` with that workload in the archive. The `opportunistic` kernel
uses `transfer` and falls back to ordered ownership on a busy table.
Queueing for the bank before admission reduced scheduler waits, but
returning metadata in registers then concentrated contention on the table.

| Shared process | Elapsed ticks | Close p99 | Queued table locks | Queued scheduler locks |
| --- | ---: | ---: | ---: | ---: |
| `opportunistic` | 19,524,566 | 9,628 | 17,825 | 35,984 |
| `queue` | 19,153,532 | 2,810 | 127,864 | 31 |
| `registers` | 24,411,756 | 5,400 | 134,872 | 27 |
| `banks2` | 8,058,236 | 1,870 | 134,582 | 21 |
| `banks4` | 3,298,128 | 816 | 63,197 | 16 |
| `banks8` | 2,490,676 | 476 | 0 | 16 |
| `hint` skip full banks | 2,512,636 | 484 | 0 | 14 |

Eight banks separate all eight workers for this live set. Larger working
sets can still spill into a peer's bank. In the independent test, probing
full banks raised lock acquisitions from 107,721 to 154,569. A relaxed
hint reduced this to 107,719 and elapsed ticks from 2,122,142 to 1,994,924.
The final check for a full process still runs with exclusive ownership.

For confirmation, alternate `control` and the selected `local` kernel at
2, 4 and 8 vCPUs, then reverse the order. The `-b` and `-c` rows give 18
observations per cell. Each entry reports the median of the run statistics.

| Workload | CPUs | Elapsed ticks, control → local | Create p99 | Close p99 |
| --- | ---: | ---: | ---: | ---: |
| handles | 2 | 2,437,050 → 1,523,303 | 738 → 319 | 716 → 312 |
| handles | 4 | 8,214,801 → 1,554,679 | 2,567 → 562 | 2,634 → 319 |
| handles | 8 | 21,058,957 → 1,984,223 | 6,464 → 753 | 6,553 → 426 |
| siblings | 2 | 5,258,684 → 1,901,391 | 1,551 → 566 | 1,404 → 370 |
| siblings | 4 | 14,072,187 → 1,925,132 | 3,509 → 566 | 3,053 → 341 |
| siblings | 8 | 31,504,155 → 2,508,868 | 7,561 → 876 | 6,731 → 479 |

Eight-vCPU grants improved from 750,171 to 984,161 RPCs per billion ticks,
but their batch p99 rose from 220,113 to 227,484. Closing grants locally
still left 43,556 queued scheduler locks in the grant profile. This is the
starting point for measuring transfer inside a route claim.

### Grant transfer

`grants` measures one client per server. The [shared-server runs](capability/fanin.csv)
also drive a single receiver on CPU 0. Each other CPU runs a client with
four outstanding calls and waits for all four replies before sending the
next batch. This bounds live attachments at 28 on eight CPUs. A warmup
checks rights and identity before 256 measured batches per client. Run
`channels fanin` and `channels fanin grants` at the prompt, or select
`fanin` and `fanin_grants` in the same scaling and lock commands above.

The first port test compared `ports` with `local` in the `-d` and `-e`
rows. The bitmap eliminated most bank lock traffic but did not by itself
improve single-pair throughput. The next trials validated handle batches
while holding the routing claims. The eight-CPU rates here use medians
of 27 observations across three boots for `grants`. The shared server
uses nine observations and a separate lock boot per variant.

| Transfer strategy | Independent RPCs/Gtick | Batch p99 | Shared server RPCs/Gtick | Shared bank claim misses |
| --- | ---: | ---: | ---: | ---: |
| `allbanks` claim both tables | 3,609,657 | 57,422 | 284,358 | 4,042 |
| `selected` stop at enough space | 3,691,930 | 56,342 | 292,927 | 3,428 |
| `coalesce` retain consecutive copies together | 3,747,053 | 56,132 | 296,845 | 3,332 |

`plan` starts with the sending CPU's bank, skips busy banks and charges
all handles to the CPU once. The `-f` and `-g` comparisons with `coalesce`
were close at eight CPUs on independent endpoints. On the shared server
the plan reached 320,134 RPCs per billion ticks, a p99 of 96,186 ticks and
zero bank claim misses. The `fan` prefix identifies these same kernels
with the new client program and drivers. `fanlocal` uses the kernel at
4159a41, which processes attached grants under scheduler ownership.

The `-b` and `-c` runs of the new workload compare `fanplan` and
`inline` with `fanlocal`. Inlining the typed lookup and specializing
message delivery had mixed results. For the last comparison, `classify`
also separates request and reply validation. `guarded` replaces its port
bitmap with a nonblocking bank claim. Both check generations and rights.
All three use byte-identical boot archives. The older kernel writes the
common statistics prefix and the new trailing grant count remains zero.

The `-h` and `-i` runs reverse the order of the three kernels on the
same pinned CPU sets. Five more boots per cell (`-j` through `-n`)
repeat the independent pairs and [shared echo](capability/contend.csv)
control. These are medians of run statistics, with 63 observations per
independent cell and 18 per shared-server cell. Each p99 measures a
batch in guest TSC ticks. Rates count completed RPCs per billion ticks.

| Workload | CPUs | Rate, fanlocal → classify | Batch p99, fanlocal → classify | Rate, guarded | Batch p99, guarded |
| --- | ---: | ---: | ---: | ---: | ---: |
| grants | 2 | 664,459 → 1,196,644 | 54,716 → 32,980 | 1,041,311 | 38,074 |
| grants | 4 | 997,718 → 1,878,091 | 83,442 → 54,192 | 1,773,525 | 55,220 |
| grants | 8 | 986,321 → 3,669,774 | 226,462 → 57,582 | 3,746,558 | 49,676 |
| cross | 2 | 1,817,503 → 2,002,619 | 22,110 → 22,266 | 1,905,660 | 22,432 |
| cross | 4 | 2,740,424 → 2,926,330 | 27,818 → 27,682 | 2,699,573 | 28,482 |
| cross | 8 | 6,028,724 → 5,938,745 | 26,712 → 27,150 | 5,998,793 | 26,926 |

| Shared server with grants | Rate, fanlocal → classify | Batch p99, fanlocal → classify |
| --- | ---: | ---: |
| 2 CPUs | 248,286 → 395,553 | 17,448 → 11,326 |
| 4 CPUs | 311,851 → 335,746 | 44,745 → 41,374 |
| 8 CPUs | 269,205 → 323,714 | 111,406 → 93,699 |

Keep `classify`. At eight CPUs its independent grant rate reached
3.72 times the control. With one server the gain fell to 20%. The
eight-CPU lock profiles show queued scheduler acquisitions dropping
from 47,148 to 265 for pairs and from 5,431 to 69 for a shared server.
`guarded` had the best eight-CPU grant p99. It also required 21,650 bank
acquisitions and 469 failed tries for shared echo. The typed port
bitmap needed 65 acquisitions and no failed tries in the same profile.
It also gave the higher grant rates on two and four CPUs.

Ordinary traffic has mixed results. On eight CPUs `cross` lost 1.5% in
rate, ordinary shared-server traffic went from 615,205 to 617,212 and
[service streams](capability/streams.csv) took 17,312,759 ticks versus
17,185,546. Shared echo elapsed ticks went from 2,332,144 to 2,679,904
on two CPUs and from 10,869,492 to 10,842,256 on eight. Keep these
controls alongside the grant results when changing dispatch or layout.
