# Scheduling coordination

The [ownership study](ownership/README.md) covers the removal of the common
writer and the effect of contention, placement and progress on KVM.

The [placement comparison](placement/README.md) measures how often
a scheduler scans remote state. The [address wait study](waits/README.md)
isolates key lookup, FIFO operations and contention. The
[endpoint study](endpoints/README.md) tests one or many receiving
threads, grant delivery, partial batches and the idle poll. The
[retirement study](retirement/README.md) compares unmap strategies,
remote acknowledgements and return to the physical allocator. The
[IRQ and clock study](time/README.md) covers interrupted services,
KVM clock validation, per-CPU alarms and short waits. The
[thread study](threads/README.md) tests the user-owned TCB and its lifetime.
The [launch study](launch/README.md) follows a command across the loader
migration and the split between init and the service manager.
The [user heap study](heap/README.md) isolates size-class ownership,
cross-thread frees and the cost of unmapping while holding a lock.
The [task study](tasks/README.md) compares exclusive requests, explicit
batches and scoped coroutines, including cancellation with a live grant.
The [integrated workload](integration/README.md) tracks service recovery,
client latency and page reclamation while applications run. The
[release comparison](integration/README.md#release-comparison) includes
historical gaps, lock profiles and a separate request distribution.

The [diagnostic review](../../plans/review.md#provisional-kvm-evidence)
records the cost of removing two test counters and an open four-CPU
snapshot regression.

The [capacity study](capacity/README.md) compares vacancy indexes and
tracks small-system costs as fixed task and handle limits are removed.

For the integrated design and comparisons of process sets, shared
waits and IPC routing see [separating unrelated processes](scopes.md).
The [simplification study](simplification.md) isolates predictions,
retry limits, polling, payload copying and validation.
The [acceptance study](acceptance.md) covers changing batch widths,
mixed destinations, bursty contention and the progress of each client.
For thread creation, migration and reclamation see
[measuring parallel lifetimes](lifetime.md).

## Measuring unrelated interference

The `interference` program runs pairs of processes on anonymous channels.
Each client exchanges 512 batches of 16 requests. It checks payloads,
tickets, reply identity and CPU placement. On two CPUs the pair shares
CPU 1. On four CPUs it uses CPUs 2 and 3. Eight CPUs run three pairs
on CPUs 2 through 7. The controller on CPU 0 waits for every client.
In `solo` it does no work during the measurement. In `interference` it
starts and joins a worker repeatedly. The worker runs on CPU 1, or on
CPU 0 for a two-CPU machine. There is no shared endpoint between the
controller and the pairs.

The controller publishes its join count once per retirement. A client
checks it after each batch, outside the timed interval. `min_overlap`
is the smallest number of whole batches bounded by observed retirements
across clients. It excludes the first and last batches observing changes.
The wall interval includes the last join. Interpret it with the slowest
client time and check progress on both sides. A faster controller can
create more interference per batch.

Use the [capture workflow](../stabilization/README.md#comparing-two-builds).
One scan of the baseline used the following commands.

```sh
d=artifacts/benchmarks/concurrency
bash scripts/capture.sh "$d/global"
python3 scripts/compare.py "$d/global" --pin 0 2 4 6 8 10 1 3 \
  --cpus 2 4 8 --tags base --timings solo interference \
  --locks solo interference grants streams retire siblings fanin_grants contend
python3 scripts/summarize.py "$d/global" --export "$d/results"
```

## Global drain at entry

The ordinary kernel's loadable bytes match `7cb7d8b`. The archive adds
the workload. A separate profiling kernel emits [per-CPU drain records](baseline/drain.csv)
with the [lock metrics](baseline/locks.csv). Ticket wait ends at acquisition.
Closure starts then and ends when the coordinator can access the data.
It includes scanning empty rows. A busy closure counted at least one
occupied CPU slot. Each such slot counts once, regardless of the number
of polls. Rejected admission counts attempts, so one operation may
contribute several. Shutdown holds the last ticket while it samples.
Its closure has completed and its hold duration is still open.

| vCPUs | [Solo rate / p99](baseline/solo.csv) | [With churn rate / p99](baseline/interference.csv) | Joins / minimum overlap | Busy closures / total under churn | Closure / hold ticks under churn |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 2,616,954 / 6,130 | 2,497,127 / 7,440 | 232 / 508 | 2,449 / 4,025 | 4,821,646 / 6,806,454 |
| 4 | 1,068,708 / 17,462 | 1,248,185 / 13,438 | 206 / 508 | 2,243 / 3,163 | 6,561,210 / 9,015,982 |
| 8 | 3,454,473 / 15,926 | 3,073,552 / 20,520 | 182 / 506 | 2,782 / 3,351 | 9,919,080 / 12,880,662 |

Rates are RPCs per billion guest TSC ticks. Timing entries are medians
of nine runs in one boot. p99 refers to the batch time. Profile counts
cover three invocations plus startup and shutdown in a different boot.
This first scan identifies costs worth testing. Cross-CPU pairs have
several timing modes, particularly on four CPUs. It takes a paired
experiment to choose a replacement.

At eight CPUs, the mixed workload recorded 80,466 rejected attempts,
4,218 occupied slots and 131,240 ticks of scheduler ticket wait.
The solo profile observed four occupied slots. In contrast, the mixed
echo and tmpfs service profile saw only two busy closures out of 282.
This motivates separate experiments on service data movement.

## Host models of admission

These historical models use a fixed eight-CPU, 32-slot universe.
For reproduction use `bench/admission` at `95a91b3` with that revision's
build files. The [current contracts](../../../tests/host/quiescence.cpp)
exercise the real process gates, including overlapping writers and reuse.

The three layouts use the same
sequentially consistent handshake. Readers publish their set and check
closure. A writer closes each selected gate and drains the corresponding
readers. A reader that discovers a peer must preserve its original
protection while extending it. The global control serializes all writers.
The other models reserve the affected process slots in ascending order
before closure. These models isolate cache traffic. They omit VM work,
posting, timer expiration and message copying.

Build `xmake build admission-bench` and run `xmake test admission-bench/admission`
for forced orderings and concurrent payload checks. For timings, run
`build/release/admission-bench rows delay 8 2 300 32 128 0,2,4,6,8,10,1,3`.
Replace the first two arguments with a layout and pattern from the table.
The numeric arguments are lanes, writers, milliseconds, bounded attempts,
delay in PAUSE instructions and CPU list. Use one writer at two lanes.
The [observations](layouts.csv) use the original Clang release harness
before wiring the checks into the same binary. Orders a and b reverse
layout order. Each lane must finish at least 64 transactions before the
deadline. Sum completed transactions and divide by time through the last
completion. Latencies sample one group of 64 every sixteen groups.

| Eight lanes, million transactions/s in orders a and b | Global, 640 B | CPU mask, 4,608 B | Process rows, 20,480 B |
| --- | ---: | ---: | ---: |
| Separate pairs (`disjoint`) | 28.30 / 30.73 | 242.33 / 220.90 | 415.65 / 411.96 |
| Same pair (`match`) | 22.99 / 33.59 | 46.95 / 28.05 | 18.95 / 22.72 |
| Discover the second slot (`extend`) | 23.46 / 35.41 | 33.77 / 38.96 | 34.05 / 34.89 |
| One shared pair with delayed reader (`delay`) | 0.64 / 0.59 | 247.68 / 268.27 | 339.89 / 337.21 |

Neither scoped layout refused a reader of an unrelated pair. Separate
rows keep unrelated writers from reading an active CPU's cache line.
They also need more space and cost another publication for a pair.
In the delayed case the other lanes dominate total throughput. Inspect
the delayed lane separately. The model checks progress while one
matching participant stays suspended. See [the kernel trials](ownership/README.md)
for process lifetime and writer serialization.

## Replaying older baselines

After the [U9 fixes](../regressions/README.md) the [mainline
comparison](recovery/interference.csv) raised the eight-CPU interference
rate from 2,946,578 to 4,195,546 RPCs per billion guest TSC ticks and
lowered p99 from 22,714 to 16,001. Two-CPU yield and wake p99 were
still slightly higher than C1.

[Four-CPU cross](legacy/channels.csv) needed a longer comparison. The
original three-boot parking result was 4,557,904. Recovered the original
volume from the capability archive and ran eight boots each of that
image, the U9 fix and the corresponding mainline image, alternating the
order on the same pinned host CPUs. The old image reached four million
in two boots. The other six were below three million. The combined
rates were 2,992,514, 3,755,451 and 3,638,573 respectively. The original
peak remains in the ledger. A stable disadvantage of mainline relative
to that image did not reproduce.

## Separating yield and wake

The [first 64 boots](tails/contend.csv) compare ordinary slice selection,
a no-competitor yield, a negative private wake check and both changes.
When no work is ready, check posted work before pending control changes.
Return immediately only when both are clear. This lowered the p99 of
16 yields from 2,482 to 2,253 at two CPUs and from 3,229 to 2,928 at
eight. The private wake check required checking the bucket before the
process waiter map. It moved wake p99 by only 13 and 17 ticks, added
a second exclusion protocol and failed to improve the mandatory wake
case. Keep the claim.

Two-CPU [obligatory relays](tails/relays.csv) took 1.94 million ticks on
the control and 2.34 million on the yield build. The workload retries
early sends. Every successful receive must block. This exposed sensitivity
to when the waiter returns and registers again. A [72-boot follow-up](registers/relays.csv)
tested reuse of live registers during the short poll with and without
each branch. Reuse with the yield change took 0.76 million ticks on two
CPUs, down from 1.91 million. The eight-CPU p99 went the other way.
Further controls below isolate the work removed.

## FS and FPU reuse

[160 release boots](fastreturn/dispatch.csv) separated cache removal
(`fsonly`), adding the uncontested yield (`fsyield`), then reusing the
registers on a proven return (`native`). `reloadcache` retained the
extra FS cache but included both other changes. `contextbase` used
the original scheduler. Each variant used the recovered archive and
the same scaling driver.

| CPUs | Variant | 16 yields p99 | Dispatch p99 | Forced relay elapsed / p99 | Cross rate / p99 |
| ---: | --- | ---: | ---: | ---: | ---: |
| 2 | contextbase | 2,492 | 1,054 | 1,939,394 / 12,728 | 2,550,638 / 16,380 |
| 2 | native | 2,270 | 1,050 | 1,491,633 / 11,692 | 2,655,689 / 12,909 |
| 8 | contextbase | 3,196 | 1,310 | 2,181,286 / 12,540 | 7,428,324 / 22,186 |
| 8 | native | 2,917 | 1,304 | 2,354,785 / 16,448 | 7,557,554 / 21,199 |

The [CPU rotation](fastreturn/dispatch.csv) still saves and restores
on every real switch. The no-competitor branch only affects
[voluntary yields](fastreturn/contend.csv) without another runnable
thread. A [blocked token](fastreturn/relays.csv) often comes back on
the original processor. Across the two-CPU runs about 513 of 515
short polls per invocation hit and reused the root. Eight CPUs saw
2,052 such hits in about 2,070 polls. Root reuse is necessary but does
not prove identity. See the [additional conditions](../../adrs/0005-smp-transitions.md).
The [IPC comparison](fastreturn/channels.csv) includes queues that send
a different thread through the ordinary path.

Another [120 boots](reloads/relays.csv) on two, four and eight CPUs
kept the identity bookkeeping and changed only what was restored.
`prior` is the original control, `plainrestore` reloads both,
`keepfs` reloads only the FPU, `keepfpu` rewrites only FS and
`skiprestore` retains both on a match. At eight CPUs the latter cut
median round-trip ticks from 8,720 to 7,287 and p95 from 10,309 to
9,435. Its p99 rose from 12,781 to 15,832 in four out of four pairs.
The median retry count went from 12 to 30. A receive cannot be skipped
and the sender pauses sixteen times on a miss. Test the interaction with
sender and receiver cache traffic before accepting the return path.
The [paired IPC controls](reloads/channels.csv) had multiple timing
modes. The two-CPU overall rate fell even though three of four individual
boot pairs improved.

## Idle notifications and CPU ownership

A sender performed a locked clear on the same idle bitmap after every
remote publication, including posts to a busy CPU. Test placement and
idle notification separately. The [144-boot series](placement/relays.csv)
compares the original protocol, live returns, then a two by two comparison.
`owner` charges the destination when it consumes its mailbox and uses
pending bits only as a hint. `rows` adds atomic per-sender contributions
with bounded modular estimates. `pad` isolates idle flags. `compact`
packs them into one word. Both flags use a write on every post.
Every variant keeps the acquired assignment until the local owner releases
it. See [dispatch](placement/dispatch.csv), [unrelated churn](placement/interference.csv)
and [many-to-one IPC](placement/fanin.csv).

| Eight CPUs | Relay elapsed | Early retries | Relay p99 | [Cross rate](placement/channels.csv) | [Wake p99](placement/contend.csv) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original | 2,644,215 | 12 | 12,571 | 7,633,647 | 874 |
| Live return | 2,546,807 | 28 | 16,324 | 7,844,192 | 893 |
| Owner, separate | 2,251,461 | 14 | 10,686 | 8,135,706 | 810 |
| Owner, compact | 2,483,391 | 44 | 17,119 | 7,869,552 | 873 |
| Rows, separate | 2,106,625 | 12 | 12,369 | 8,012,510 | 828 |
| Rows, compact | 2,310,060 | 28 | 16,168 | 8,080,406 | 852 |

The compact flag reproduced the retry and p99 increase with both
accounting schemes. The separate flags removed it. This isolates
the shared update on the wake path. It does not measure individual
cache transfers. The new return path lets the peer reach its next send
earlier while the old sender is still finishing the previous wake.

The [150-boot comparison](busypolicy/relays.csv) replaces the unconditional
write with a check ordered after the post. A busy receiver only requires
a load. The [idle handshake](../../adrs/0005-smp-transitions.md) also
applies to control paths that previously relied on global exclusion.
The separate flag with a busy check (`readpad`) cut relay p99 from
17,126 to 8,687, 18,052 to 5,325 and 13,891 to 10,911 at two, four and
eight CPUs respectively. It also improved [eight-CPU cross](busypolicy/channels.csv)
and [unrelated churn](busypolicy/interference.csv). The four-CPU cross
rate varied by mode again. Compare [fan-in](busypolicy/fanin.csv) and
[mixed waits](busypolicy/contend.csv) alongside those rates.
The separated flags cost 512 bytes across eight CPUs instead of 64.
Select owner counts to remove the all-sender scan from placement.
