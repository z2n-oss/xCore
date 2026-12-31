# Growing the task directory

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
