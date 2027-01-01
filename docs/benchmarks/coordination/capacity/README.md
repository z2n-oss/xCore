# Growing the task directory

The [wake comparison](wakes.md) covers destination storage and the
repeatability of the KVM results.

## After a peak

Run `xmake test growth-bench/growth` for the short rollback, generation
and page return checks. After `xmake build growth-bench`, use
`build/release/growth-bench --measure` for lookup, resolution and
replacement at fixed live populations after different peaks. Use
`--validation` for a skewed mix of live lookups, stale IDs and replacement
across dispersed slots.

The [host harness](../../../../bench/growth.cpp) exercises production
task storage with one ordered writer and a synthetic page provider.
It reports retained directory pages separately from live object pages.
For repeated operations p99 describes the distribution of mean nanoseconds
per operation in batches of 128. Admission and guest scheduling costs
require separate KVM measurements.

The [supervisor comparison](services.md) covers child registration,
service decisions and the trade-offs in small and large populations.

The [width review](widths.md) separates CPU IDs from counts and records
which narrower layouts actually save memory.

### Keeping small jobs local after a peak

The [host medians](lookup.csv) cover eight rotations per case on
CPU 10. Lookup of the original 24 live IDs costs about 1.03 ns for
a process and 1.88 ns for a thread before and after a 65,664-slot
peak. The permanent directories then hold 1,030 and 516 pages
respectively, plus one payload page per live object. Directory pages
preserve generations and published gate addresses.

Replacement has a different cost. The original free list placed the
last returned group at its head. Replacements therefore accessed the
extended tiers even when there was space in the first segment. A second
head for that segment costs one pointer per directory and no extra
metadata per cell. Process replacement after growth fell from 104.09
to 82.34 ns and thread replacement from 97.02 to 79.10 ns. In the
dispersed 37-live case after a 65,539-slot peak, mixed operations fell
from 22.80 to 16.27 ns for processes and 24.81 to 17.34 ns for threads.
The larger dispersed set still pays for a larger working set.

A separate candidate used the closure link itself as a closed bit.
At 65,539 processes this cut retained pages from 1,029 to 516. The
common direct lookup rose from 1.03 to 1.87 ns. This representation
also relies on single-writer list ownership. Keep direct-tier reuse
and reconsider gate layout as part of independent process ownership.

### KVM growth checks

[Paired medians and boot results](directory.csv) cover two screens
on pinned 2, 4 and 8 vCPUs, using host CPUs 0, 2, 4, 6, 8, 10, 1 and 3.
Each timing boot has nine samples after warmup. The first 120 boots
at `e88dc78` compare the original, direct reuse, compact link and
combined changes. They include 24 separate lock profiles. The next
120 use the guest at `b5c06aa` with the corrected page check.
In this series `fresh` and `after` have identical image and driver
bytes. Only the latter runs the population test before warmup.
`first` and `compact` apply the corresponding change independently
after the same peak. Use `--after-growth` with the directory names
to repeat the preparation in `scripts/compare.py`.

| Change in pooled median, 2 / 4 / 8 vCPUs | After vs fresh | Direct reuse vs after | Compact gate vs after |
| --- | --- | --- | --- |
| Lifetime rate | −2.5 / −3.5 / −2.6% | +3.0 / +2.3 / +0.8% | −1.4 / −0.8 / −1.3% |
| Lifetime p99 | +1.4 / −6.1 / +1.3% | −0.5 / −3.9 / −1.2% | +1.2 / +1.2 / +0.8% |
| Cross-CPU rate | −0.7 / −0.3 / +0.7% | −1.5 / −1.8 / +0.6% | −1.1 / −1.0 / −0.2% |
| Grant rate | −1.0 / −1.0 / +0.7% | +10.3 / +8.5 / +0.5% | +10.7 / −0.7 / +0.1% |
| Dispatch time | +1.1 / +1.4 / +0.4% | +1.9 / 0.0 / −0.6% | +0.8 / +7.1 / +1.4% |
| Echo and tmpfs time | +0.8 / +0.2 / −1.4% | +1.0 / −0.6 / +1.7% | +0.8 / −0.6 / −0.3% |

Minimum progress in the lifetime test changed by at most 1% after
growth. Grant timing varies across boots. The free-list comparison
directly measures slot reuse. It cannot explain all changes in IPC.
### Separating slot order from image layout

The [current control](p06/channels.csv) is `6b6acab`. In 144 boots,
including 18 independent lock profiles, cross-CPU throughput with direct
reuse fell 13.8 / 7.4 / 3.8% and p99 grew 11.5 / 47.9 / 16.9%.
The timed exchanges use no allocations from either task directory.
The [frame return](p06/reclaim.csv) alternative changed the addresses
of both `reschedule` and `route_batch` by another 208 bytes. Cross-CPU
throughput then rose 20.5 / 5.7 / 4.4% against direct. Dense reclaim
p99 changed −0.6 / +0.9 / +1.2%, with slightly longer total times.
Keep the existing frame bands. There is no basis for selecting a
particular alignment or changing IPC based on these results.

The `layout` series in [directory.csv](directory.csv) holds the code
constant. An experimental selector changed one byte at file offset
159744 in the kernel and 1237504 in the volume. A first harness used
the wrong free list on extension and failed before timing. Both corrected
modes passed the registry test. The 120 valid boots compare one chain
to direct priority, both fresh and after growth. In the latter test
the lifetime rate rose 0.9 / 6.2 / 1.9%, winning all six pairs.
Cross-CPU rate changed +3.0 / −3.0 / +0.4%. Four-CPU p99 still varied
considerably, rising 18.7% after growth in this control. Even the two
fresh cases with identical slot choices differed by 10.7% in rate on
four CPUs. Code layout and run variation remain confounders. The
small-job benefit after growth also appears in host replacement and
does not require a hot IPC branch. Ship the two heads without a selector.

[Lifetime throughput](p06/lifegroup.csv) remains 11.2 / 20.6 / 23.7%
below the previous accepted identity stage, or 13.7 / 38.4 / 66.3%
below the earlier per-topology best. The selected image's cross-CPU
rates trail those historical bests by 31.0 / 32.4 / 17.6%.
[Service time](p06/streams.csv) is 6.7 / 3.4 / 2.3% above its best.
Keep these as C3 comparisons, including the [dispatch](p06/parallel.csv)
and [sparse](p06/stride.csv) controls. The capacity review establishes
a bound on work after growth. It has not recovered all these losses.

### Independent wake check

The selection was saved before opening manifest
`d18b2a87c43baffa8b379723d82c7e2c1860f3d9c46a990220ba2891fb1294e8`.
Only the host driver needed adaptation to the current boot sequence
and field separators. The two test kernels matched the selected releases
byte for byte. Both passed the first functionality run during lint.
[Two further orders](wakecheck.csv) ran without a concurrent build or
lint. Each boot ran a warmup and three unseen seeds. Seven lanes each
sent 16 bursts and received 96 deliveries per seed. Resource balances
returned to the warm level. The median of the six per-seed p99s on
2 / 9 / 65 vCPUs changed from 15,511 / 38,965 / 48,450 to
13,926 / 29,449 / 45,390 TSC ticks. The median maximum lag fraction
increased by 0.22 / 0.46 / 0.58 percentage points. These unpinned
samples check progress and arithmetic. The wide guest oversubscribes
the host. Do not use them to tune scheduling.

## Free space

A task needs any free slot. Allocation can consume its last free bit,
and releasing a slot must succeed even if there are no spare pages.
The directory also has to remember each generation after release.

The [host comparison](../../../../bench/vacancies.cpp) replays the same
logical retirements and replacements against four representations.
Every run drains the remaining vacancies and proves that they and the
live objects cover the universe exactly once. The measured interval
excludes preparation and validation. It includes any storage change
required during churn. The local segment candidates store a word or a
two-word hierarchy and a next link per group. The global hierarchy
allocates a summary over nonempty words. The Roaring-inspired candidate
splits a key into two 16-bit parts, indexes nonempty blocks and keeps
the low keys sorted until their storage reaches that of a bitmap.
It then retains the bitmap. No run containers or external library are
involved. These results apply to these implementations.

Run `xmake build vacancies-bench` in release mode and pin
`build/release/vacancies-bench` to one host CPU. These samples used
CPU 10. Each trial rotates the order of four implementations and uses
a common seed for all four. The table shows the median of eight rounds
in ns per return and replacement. [All observations](vacancies.csv)
include the size of the index alone, excluding the task directory,
object payloads and allocator overhead. The isolated benchmark uses
compact headers. The kernel embeds the headers in directory pages.

| Slots | Initially free | Hierarchy | Containers | 64 per group | 128 per group |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 128 | 0 | 8.85 | 13.20 | 4.84 | 6.30 |
| 4,096 | 2,048 | 9.11 | 17.25 | 5.68 | 8.71 |
| 65,536 | 512 | 14.67 | 17.29 | 6.41 | 9.95 |
| 1,048,576 | 8,192 | 31.05 | 57.26 | 13.13 | 22.58 |
| 1,048,576 | 524,288 | 11.11 | 18.35 | 7.54 | 13.95 |

A sparse container wins space. At 1,048,576 slots with 8,192 holes it
uses at most 49,976 bytes, against 133,312 for the hierarchy and
393,248 for the 64-slot groups. Its sorted insertions can move many
keys. A return can also allocate. With 64-slot groups the index costs
less than half a byte per slot alongside the permanent identity and
routing records. A single bit scan and a direct link suffice. Choose
that design for task allocation. It imposes no policy on how to encode
CPU sets, message queues or per-object membership.

The separate [validation trace](bursts.csv) uses `--validation`, 37
distinct releases before each refill and totals of 193, 65,539 and
262,147. The 64-slot groups had the lowest median in all six cases.
At 262,147 slots and 6,096 holes the medians were 8.46, 17.54 and
45.11 ns for the chosen design, global hierarchy and containers.

## Small-system checkpoint

The [C2 release build](../acceptance.md) at `a75eed8` reproduced kernel
`86b7c131602b`. The identity build at `10ba26b` uses `31dd2e6e615c`.
Both drivers match byte for byte. The guest ABI changed along with the
kernel. Compare complete systems with the same workload sources.
The 72 checked boots use the same KVM machine and pins as C2, two
alternating orders with nine timed samples per boot and separate
instrumented runs for handles and transfers.

| Median change from C2 | 2 CPUs | 4 CPUs | 8 CPUs |
| --- | ---: | ---: | ---: |
| [Sibling handle elapsed](../identity/handles.csv) | 0% | +1% | +2% |
| [Grant throughput](../identity/channels.csv) | −4% | −15% | −10% |
| Grant batch p99 | +8% | +44% | +15% |
| Cross-CPU throughput | −4% | −2% | −3% |
| [Echo and tmpfs elapsed](../identity/streams.csv) | +7% | +4% | +5% |
| [Thread lifetime rate](../identity/lifegroup.csv) | 0% | 0% | −2% |

The transfer, plain IPC and stream changes need attribution. Both boot
orders lost throughput on all three topologies. Keep these results,
[lock samples](../identity/locks.csv) and [drains](../identity/drain.csv)
open through the directory transition. Separate task names, the wider
reply token and handle layout before attributing cost to any one change.
Repeat on the integrated kernel and compare with the historical ledger
before accepting the performance of this stage.

## Active timers

The scheduling fixture replays the old bounded indexes in
[the host benchmark](../../../../bench/scheduler.cpp) alongside the
intrusive deadline heap. Use `XCORE_BENCH_CPU=10 build/release/scheduler-bench --timers 4969`.
All candidates check their selections against an independent ordered
model. The new candidate includes its actual leaf lock and explicit
removal before a replacement. The old indexes do not include remote
synchronization. A header reports the size of the entire host fixture.
In the kernel, only a live thread carries the node. An idle CPU has
no tree of leaves to initialize.

[The nine rounds](deadlines.csv) show a real local cost. With 96 timers
the active version took 27.21 ns per operation on ordinary traffic and
34.67 ns under churn. The old tournament took 4.90 and 8.32 ns.
The comparison combines locking, intrusive links and explicit deletion.
The old table requires a leaf per possible thread on every CPU and can
leave a stale leaf after a remote wake. Use it as a cost reference.
Isolate the leaf lock and check wake latency on KVM before closing this
performance issue.

## Admission and scheduling checkpoints

Use the same complete images, release mode and paired driver as the
identity check. Four captures share the same archive. Each has 30
verified boots. `cibefore` reuses `cid64`. `cigates` is the stable-gate
implementation at `1a77965`. `citime` adds active deadlines and the
device allocator at `97abaab`. `ciready` adds intrusive ready, post and
control queues at `a9a8d01`. These are cumulative checkpoints. Timing
alone cannot separate code placement from an algorithmic change.

| Change from cibefore to ciready | 2 CPUs | 4 CPUs | 8 CPUs |
| --- | ---: | ---: | ---: |
| [Echo and tmpfs elapsed](../gates/streams.csv) | −4.4% | −6.1% | −4.8% |
| [Grant throughput](../gates/channels.csv) | −1.7% | 0.0% | −1.2% |
| Cross-CPU throughput | +1.7% | −5.9% | −3.2% |
| [Contended total time](../gates/contend.csv) | −3.7% | +3.2% | −9.1% |
| [Timer p99 in ms](../gates/deadlines.csv) | 4 → 9 | 9 → 5 | 7 → 10 |

Both orders improve stream elapsed time. Both lose cross-CPU rate at
four and eight CPUs. Timer tails remain coarse and variable, including
with the original timer and the gate change alone. The timer checkpoint
also loses 28% on four-CPU grants. That loss disappears after the queue
change. Recheck the complete system with independent work before drawing
a causal conclusion or accepting the residual costs.

## Full task population

Run `xmake test system/population` with `XCORE_ACCEL=kvm`. A parent
holds 137 children, 274 client threads and 24 additional workers live at
once. Each child has two simultaneous clients. Across three waves this
checks 822 transfers, deadlines, stale process and thread identities,
and accounting after reuse. `system/smp` also runs 138 threads in one
process and keeps 67 direct children live while replacing one. The
first wave warms pages, including the permanent generation directory.
Check live objects after each wave. Require equal free page counts
after two complete runs. The supervisor consumes exit records in order
and may still own some child payloads when the parent finishes waiting.
The foreground response marks completion of the parent's exit too.
This measures recovery at a fixed peak. The metadata of a higher peak is retained.

## Separating the identity changes

The same scaling driver ran five complete images in both orders on
2, 4 and 8 vCPUs. Each observation uses nine post-warmup samples per
boot. One separate profile per topology and image measures locks on
the grant workload. All 135 boots passed verification. The
[history ledger](../../history/stages.csv) includes the originals,
the gate checkpoints and these reruns. The local manifest
`artifacts/benchmarks/concurrency/names.sha256` indexes 593 files and has SHA-256
`44c390ea9b23ffc95b20cf8a09f8eea13e83e28443c6671157c342d8d63be14f`.

| Capture | Revision | Cumulative boundary |
| --- | --- | --- |
| ciinitial | a75eed8 | C2 |
| cipid | 4334208 | Full PID and TID |
| citoken | 4c4a441 | Full reply identity |
| cihandles | 10ba26b | Dynamic handles and ports |
| citasks | 9f3ddf5 | Stable gates, active scheduling structures and dynamic tasks |

| Median change from ciinitial to citasks | 2 CPUs | 4 CPUs | 8 CPUs |
| --- | ---: | ---: | ---: |
| [Grant throughput](../names/channels.csv) | −6.4% | −8.0% | −4.4% |
| Grant p99 | +3.0% | +4.5% | −10.6% |
| Cross-CPU throughput | −9.5% | −20.8% | −7.6% |
| Cross-CPU p99 | +51.9% | +39.7% | +12.0% |
| [Echo and tmpfs elapsed](../names/streams.csv) | +1.5% | −3.1% | +0.8% |
| [Thread lifetime rate](../names/lifegroup.csv) | −8.3% | −7.8% | −11.0% |
| Thread lifetime p99 | +2.2% | +11.2% | +9.7% |

The cross-CPU rate falls in both orders on all three machines. At four
CPUs it already falls 15% at cipid. At two CPUs the first clear loss
comes later. Four-CPU grant rate dips 21.5% at citoken and recovers
partly with the wider handles. [Lock measurements](../names/locks.csv)
show zero failed handle claims at four CPUs for all five images.
The number of scheduler acquisitions on grants changes from 483 to
486 and the mean time held rises from 2,516 to 3,672 TSC ticks.
The new timer column is empty where the original report omitted it.
These counters alone cannot assign the change to the wire width.

Keep the losses open. Four-CPU cross-CPU throughput remains 27.6% below
the best earlier trial. The eight-CPU thread lifetime rate
is 61.1% below the earlier reclamation trial. Isolate the new payload
allocations, queue representation and frame placement before considering
routing changes. Check independent mixes and queue occupancy alongside
the original workloads.

## Supervisor

The [supervisor study](services.md) measures PID churn, misses, list
walks, idle scheduling and dependency updates with up to 1,021 live
records. It includes the costs of losing a small, fixed table.

## Physical frame bands

Both images use the original low-memory boot protocol, the same boot
archive and identical timing binaries. Compare `cinormal` at `2a2d1d7`
with `cibands` at `5be63e7`. The latter replaces the whole-PFN index
with mapped metadata and links only nonempty groups within each arena.
The alternate order, three topologies and two separate lock workloads
produced 84 verified boots. The local `bands.sha256` covers 356 files.

| Median change | 2 CPUs | 4 CPUs | 8 CPUs |
| --- | ---: | ---: | ---: |
| [Sparse stride time](../bands/stride.csv) | −1.3% | −2.5% | −12.3% |
| Sparse unmap p99 | +0.6% | −2.2% | −14.3% |
| [Parallel reclaim time](../bands/reclaim.csv) | −0.6% | +1.1% | −3.8% |
| Dense reclaim p99 | +6.4% | +5.7% | +2.7% |
| [Lifetime rate](../bands/lifegroup.csv) | −0.7% | −2.6% | −2.0% |
| [Cross-CPU rate](../bands/channels.csv) | +11.8% | +0.3% | −0.3% |
| [Echo and tmpfs elapsed](../bands/streams.csv) | −1.9% | −2.0% | +1.2% |

Dense p99 rose in all six pairs. The [allocator lock](../bands/locks.csv)
saw nearly the same number of acquisitions. Mean hold time fell from
84, 84 and 95 ticks to 79, 79 and 92 ticks. Four and eight CPUs queued
more often, while two queued less. Separate grouping and metadata
traffic from lock effects when testing the CPU-sized version. The
two-CPU channel result also warrants a control for address placement.
