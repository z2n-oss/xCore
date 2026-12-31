# Separating unrelated processes

## Method

Use the [paired KVM procedure](README.md#measuring-unrelated-interference)
with the same aligned ELF boot archive and the same uninstrumented driver.
In each series the original order and reverse order form a pair of boots
per variant and CPU count. Each boot has a warmup and nine measured runs.
Use the pooled median. Keep the distribution of run percentiles and boot
medians separate. One additional lock build per selected workload and
topology profiles three invocations including startup and shutdown.

The new [drain report](isolation/drain.csv) has an eighth field per CPU.
A closure includes the initial process set, possibly empty, and each
subsequent expansion that adds processes. A busy closure encountered
at least one conflicting CPU. Each CPU counts at most once in each
expansion. Subtract `extensions` from `closures` and add failed try
closures to recover the number of acquired writer tickets. The readers
also verify the previous 56-byte format and supply zero extensions.
Admission refusals count failed initial attempts. They are not a count
of calls that eventually needed the ordered path. Measure the [ticket
and hold times](isolation/locks.csv) separately.

## How far a writer has to wait

[345 boots](isolation/interference.csv) cover nine timing workloads and
five lock workloads. Compare the change in **completed worker lifetimes**
as well as the rate of unrelated IPC. Workers are not rate limited.
A faster controller can compete for CPU and memory more often per batch.

| Build | Admission |
| --- | --- |
| `alignbase` | T2 and the independent ELF alignment fix, original waiter layout. |
| `scoperef` | The [selected wait layout](thread.md#wake-result-and-layout-choice). Original global exclusion. |
| `taskall` | The new participants, queue locks and separate process bits. Every writer still requests all bits. |
| `scopetry` | A writer covers the processes it touches. A local route can extend its own row to cover a peer. |
| `guessfirst` | Predict the peer from a published port locator or thread owner. Revalidate it under protection before using the object. |

| CPUs | Variant | Busy closures / total | Extensions | Initial refusals | Closure / held, million ticks | Worker joins | Unrelated RPCs per billion ticks | Batch p99 |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | scoperef | 2,410 / 4,031 | 0 | 635 | 2.59 / 4.49 | 206 | 3,301,384 | 5,231 |
| 2 | scopetry | 1 / 5,254 | 221 | 0 | 0.81 / 2.87 | 318 | 3,178,951 | 5,197 |
| 2 | guessfirst | 0 / 5,400 | 224 | 0 | 0.81 / 3.00 | 320 | 3,279,497 | 5,029 |
| 4 | scoperef | 1,685 / 2,781 | 0 | 3,047 | 3.84 / 6.44 | 169 | 1,500,645 | 12,643 |
| 4 | scopetry | 1 / 4,574 | 224 | 0 | 0.70 / 3.65 | 212 | 1,698,954 | 9,785 |
| 4 | guessfirst | 0 / 4,832 | 228 | 0 | 0.70 / 3.76 | 220 | 1,624,742 | 11,002 |
| 8 | scoperef | 2,173 / 2,964 | 0 | 74,809 | 5.51 / 7.95 | 154 | 4,437,216 | 14,272 |
| 8 | taskall | 2,215 / 2,873 | 0 | 71,420 | 5.03 / 7.56 | 150 | 4,638,984 | 13,462 |
| 8 | scopetry | 0 / 4,105 | 282 | 10 | 0.77 / 3.84 | 236 | 4,041,470 | 12,430 |
| 8 | guessfirst | 0 / 3,572 | 286 | 16 | 0.73 / 3.56 | 180 | 5,026,201 | 10,401 |

The forced full set still waits on unrelated readers. The reduction in
waiting requires naming owners. It does not guarantee faster IPC.
At eight CPUs `scopetry` finishes many more joins but fewer RPCs.
[Without churn](isolation/solo.csv) its throughput is within 1% of
`scoperef`. The [two-CPU shared receiver](isolation/fanin.csv) dropped
from 957,311 to 832,762 with `guessfirst`. Keep this case in the next
comparisons. [Grant transfers](isolation/channels.csv) at two and four
CPUs recovered from 1.17 and 2.06 million with `scoperef` to 1.44 and
2.42 million with `guessfirst`. [Services](isolation/streams.csv),
[thread lifetime](isolation/threadlife.csv) and [mixed
IPC](isolation/contend.csv) remain separate controls.

## Where to store active readers

The [165-boot series](grids/interference.csv) repeats `scoperef`,
`scopetry` and `guessfirst` as `gateold`, `gatewide` and `gatehint`.
The other two use late peer discovery. `slotisol` has a closed word
and eight reader lines for each of 32 processes, totaling 18,432 bytes.
`groupediso` shares one such set among each four adjacent processes,
4,608 bytes. The single set occupies 576 bytes. All versions retain one
ordered writer. Each distinct set touched by a reader requires another
publication. This differs from the earlier isolated [host
models](README.md#host-models-of-admission).

At eight CPUs, the single set with late discovery reached 5.00 million
under churn with a p99 of 11,268. Individual rows reached 4.46 million
and 12,285, grouped rows 5.05 million and 9,946. With [independent
IPC](grids/channels.csv) the rates were 8.40, 8.25 and 8.38 million.
The grouped version increased the [mandatory shared
wake](grids/relays.csv) interval from 1.95 to 2.18 million ticks.
The [shared receiver](grids/fanin.csv) on four CPUs fell from 1.25
million to 1.09 million. Keep the single CPU row for now.

## Waiting for a shared word

[60 boots](buckets/relays.csv) compare the original gate (`oldword`),
a fair ticket for every bucket with process coverage (`fairword`),
the same design with shared wakes forced through ordered control
(`longword`) and a lock with one privileged waiting writer and a
release store (`claimword`). All three scoped builds keep the same
IPC route. Private keys can collide with unrelated waits. Even a writer
that excludes a process still has to protect the links of neighboring
nodes in its bucket.

With eight CPUs, forcing shared wakes through control increased p99 from
11,040 to 41,168 and elapsed time from 2.07 to 6.56 million ticks.
The single-writer lock cut the interval to 1.82 million and reduced
[mixed wake p99](buckets/contend.csv) from 891 to 826. The [original
gate](buckets/locks.csv) still had a shorter mandatory wake tail of
9,532. Test identifying the relevant owners once under the bucket
before taking on a second synchronization primitive.

[135 more boots](onepass/relays.csv) keep the original, bucket ticket
and single-writer claim as `waitold`, `waitextend` and `waitcas`.
`firstwait` and `firstclaim` respectively take the ticket or claim before
publishing any process bits. This saves a second publication on a shared
hit. It also keeps the bucket busy across the first publication and
requires a separate retry loop.

| CPUs | waitold | waitextend | firstwait | waitcas | firstclaim |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 1.476 / 10,513 | 1.530 / 13,090 | 1.513 / 13,470 | 1.173 / 9,908 | 1.280 / 10,132 |
| 4 | 1.409 / 7,869 | 1.545 / 8,400 | 1.514 / 10,767 | 1.488 / 7,904 | 1.531 / 7,939 |
| 8 | 1.897 / 10,180 | 1.990 / 10,718 | 1.843 / 12,099 | 1.781 / 10,340 | 2.058 / 9,354 |

Each cell shows millions of ticks per run and the median of the run
p99s in ticks. `waitcas` beat `waitextend` in all four pairs at two CPUs
and three at eight. The four-CPU median still exceeded the old one by
5.6%. The one-publication alternative gave up most of that gain, with
[mixed IPC](onepass/contend.csv) taking 1.85 instead of 1.65 million
ticks at two CPUs. Use the claim with an ordered waiter and the common
admission loop. Recheck four CPUs in the integrated build.

## Discovering the destination

[240 boots](routing/interference.csv) compare the original gate
(`hintold`), late extension (`hintext`), predicting the origin of a
reply from the permanent thread directory (`replyhint`), also caching
the last sender, port handle and destination on the CPU (`localhint`)
and reading both permanent directories (`hintroute`). A hint can
only propose a bit for exclusion. It can never name a live object
for dereference. Validate the capability or reply token every time.

| CPUs | hintold | hintext | replyhint | localhint | hintroute |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 3.26 / 206 | 3.19 / 322 | 3.19 / 322 | 3.23 / 318 | 3.29 / 316 |
| 4 | 1.72 / 162 | 1.74 / 200 | 1.89 / 178 | 1.62 / 220 | 1.72 / 202 |
| 8 | 4.87 / 147 | 4.46 / 212 | 4.73 / 199 | 5.03 / 184 | 4.50 / 212 |

Each cell reports millions of RPCs per billion guest TSC ticks alongside
completed worker lifetimes. At eight CPUs `localhint` improved both
RPC rate and p99 in four of four pairs. The latter fell from 12,036
to 10,324. The previous two-CPU loss for `guessfirst` on a
[shared receiver](routing/fanin.csv) did not repeat. Its identical
`hintroute` image reached 970,338 against 954,504. On [independent
channels](routing/channels.csv) two-CPU `localhint` still lost 1.3%
of throughput in four of four pairs. At four CPUs grant throughput
dropped 6.6% with a 15.8% higher p99. Test whether a hint that follows
a thread across preemption and migration helps.

[Another 240 boots](learning/channels.csv) compare the old and late
policies (`prevhint`, `latehint`) and the same CPU cache (`bycore`)
with a thread-local destination for requests only (`bysender`) and
one for both directions (`bilateral`). Both thread variants use four
bytes of existing padding. At four CPUs grants recovered to 2.31 million
for `bycore` and 2.35 for `bysender` against 2.28 for `prevhint`.
`bilateral` dropped to 1.80 million with a p99 of 57,520. The four-CPU
[shared receiver](learning/fanin.csv) reached 1.29 million on `bycore`
against 1.07 on `prevhint` and 1.22 on `bysender`. At eight CPUs
`bycore` again delivered [more work under interference](learning/interference.csv)
on both axes. Independent channels retained 8.50 of 8.53 million.
`bysender` dropped to 8.14 million. Keep the CPU hint. The two-CPU
independent pair still trails the control by 2.1%.

A cached entry includes the full sender ID, port handle and one numeric
process bit. An incoming reply can use the permanent thread-owner cell.
Every route validates the live identity and authority inside the published
set. A changed destination requires extending that set and checking the
binding again. The integrated build drops predictions on an admission
refusal. A stale hint cannot keep an unrelated route waiting. A local
test holds the predicted bit closed through the entire operation.

## Combined process sets

The [207-boot comparison](scoped/interference.csv) uses the original
`profold` volume, the CPU hint alone on top of process admission
(`profcache`), and the combined `narrow` build. The latter uses the
same claim primitive for words and IPC, with a priority bit only on
word buckets. It rechecks control changes before taking a ready thread
after any handoff. A replacement keeps its transferred pressure credit
if a stop is pending. All three use the same boot archive and driver.

| vCPUs | Busy closures, old → narrow | Admission refusals | RPCs per billion ticks | Typical p99 | Worker joins |
| ---: | --- | --- | --- | --- | --- |
| 2 | 2,249 of 4,024 → 0 of 5,326 | 646 → 0 | 3,352,377 → 3,232,048 | 5,132 → 5,058 | 206 → 318 |
| 4 | 1,984 of 2,977 → 1 of 3,292 | 378 → 0 | 2,046,782 → 2,054,416 | 8,780 → 8,006 | 151 → 176 |
| 8 | 2,014 of 2,919 → 2 of 3,707 | 48,160 → 9 | 5,055,966 → 5,159,738 | 11,587 → 9,980 | 149 → 179 |

At eight CPUs [closing](scoped/drain.csv) took 0.74 instead of 3.88
million ticks over the instrumented run. [Total time holding the
ticket](scoped/locks.csv) fell from 6.55 to 3.99 million. With [no
interference](scoped/solo.csv), RPC rate changed by −1.7%, +3.4% and
+0.9% at two, four and eight CPUs. The [shared wake](scoped/relays.csv)
loss at four CPUs did not reproduce. Elapsed time fell 19.5%. Two
CPUs took 7.6% longer than the paired original, while the earlier
four-pair claim experiment favored the new mechanism. Recheck with
the subsequent CPU lookup variants.

The [service workload](scoped/streams.csv) fell from 12.32, 12.60 and
12.65 million ticks to 12.05, 12.30 and 12.38 million. The median
[local worker lifetime](scoped/threadlife.csv) was 7,904, 7,508 and 7,672
ticks. The [independent pair](scoped/channels.csv) at two CPUs achieved
2.70 million, down from the paired 2.76 and the earlier 2.83 million
with `gateold`. The [mixed IPC](scoped/contend.csv) leg took 1.88
million ticks against 1.68 paired and 1.52 in the earlier `stashlate`
trial. Focus on CPU-local lookup costs before changing task lifetime.

## CPU-local lookup costs

[360 paired boots](lookup/channels.csv) compare six builds at two, four
and eight CPUs. `holdold` and `holdnew` are the original and integrated
kernels. `scratch` passes the CPU scratch address through every batch
operation. `asmid` inlines volatile GS assembly and `segment` uses an
inline Clang GS address-space load at a checked offset. `fused` combines
the Clang load and scratch reference. These GS tests affect the kernel
while it owns the CPU. They are independent of [user FS and
TLS](../../plans/thread-context.md).

| CPUs | Metric | holdold | holdnew | scratch | asmid | segment | fused |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | Cross elapsed | 2.886 | 3.054 | 3.284 | 2.966 | 2.968 | 2.966 |
| 4 | Cross elapsed | 2.929 | 3.102 | 3.672 | 3.980 | 3.618 | 3.352 |
| 8 | Cross elapsed | 3.818 | 3.916 | 4.068 | 3.910 | 3.888 | 3.870 |
| 2 | Mixed elapsed | 2.233 | 2.330 | 2.533 | 2.362 | 2.199 | 2.306 |
| 4 | Mixed elapsed | 4.392 | 4.634 | 5.342 | 4.876 | 5.391 | 4.868 |
| 8 | Mixed elapsed | 8.866 | 9.017 | 9.793 | 9.398 | 9.974 | 9.161 |

Elapsed times are in millions of guest ticks. The GS load eliminated all
40 direct calls to the CPU ID function in the release kernel. At two
CPUs it narrowed the independent-pair rate gap from 5.5% to 2.8% and
improved [mixed IPC p99](lookup/contend.csv) by 23% against the original
gate. At four and eight CPUs that IPC leg took 22% and 12% longer in
the pooled medians and lost all four pairs. Neither inlining assembly
nor carrying a scratch reference removed those losses. The GS load
improved [eight-CPU wake p99](lookup/relays.csv) by 13% but lost at
two CPUs. The [interference](lookup/interference.csv) rates of the
integrated build beat the original in every pair at four and eight
CPUs. Retain the original CPU lookup. Next isolate the fixed-size
message copy inside the claimed interval.

## Message delivery under the endpoint claims

The request and reply paths copy a 192-byte message, including all
152 text bytes. Binary protocols can use the array even when the text
length is zero. Keep all bytes, the frozen SQ prefix and the single
CQ publication. The [first 240 boots](payload/channels.csv) change
only the direct message assignment. `payold` and `payref` use the old
and integrated kernels. `payrep` asks Clang for an inline copy, `payloop`
inlines the generic short-copy implementation with a known length and
`payline` fully unrolls six 32-byte transfers. Disassembly of `payrep`
shows one `rep movsq` per message, with no call to `memcpy`. The
delivery function shrank from 915 to 901 bytes. Full unrolling grew it
to 1,488 bytes.

| CPUs | Independent RPCs per billion ticks, payold → payrep | p99 | Mixed IPC, million ticks | Interference rate change |
| ---: | --- | --- | --- | ---: |
| 2 | 2.77M → 3.26M | 13,348 → 10,520 | 1.71 → 1.52 | −9.3% |
| 4 | 5.01M → 5.34M | 18,559 → 15,181 | 3.91 → 3.74 | +19.5% |
| 8 | 8.55M → 9.34M | 19,358 → 17,288 | 8.24 → 8.30 | +18.5% |

At two and eight CPUs `payrep` beat the global gate in all four pairs
on both independent RPCs and grants. Its two-CPU [interference
rate](payload/interference.csv) lost all four pairs. Four-CPU
[mixed IPC p99](payload/contend.csv) more than tripled. That test
uses a single shared server that may queue requests. Isolate the
complete event copy on dequeue and the SQ freeze separately.

[189 more boots](frozen/channels.csv) keep the previous three controls
as `copyold`, `copybase` and `copymsg`. Starting with `copymsg`,
`payqueue` inlines the copy of the entire queued event, and `payfull`
also inlines the complete contiguous SQ copy when every slot is used.
`payword` and `payboth` use word moves for every size of SQ segment,
with the queued event change only in `payboth`.

`payfull` reached 3.29, 5.57 and 9.05 million independent RPCs per
billion ticks. But four-CPU [mixed p99](frozen/contend.csv) remained
high in both pairs. The pooled p99 was 105,350 against 44,821 for
`copyold` and 38,034 for `copybase`. Even at two CPUs, the same
`copymsg` volume lost a previous win in the mixed interval. In
[interference](frozen/interference.csv), `payfull` completed 350
lifetimes at two CPUs against 206 on the original. The RPC rate fell
from 3.28 to 2.95 million. This workload pins the two communicating
threads together at two CPUs. There were [no remote wakes or
queue insertions](frozen/handoff.csv) in either boot. Changing just
the indirect path cannot repair the local loss.

## Polling and locality

The [192-boot sweep](spin/channels.csv) keeps word polling fixed at
256 iterations. `laneold` and `lanenew` repeat the original and scoped
controls. The other variants use the `payfull` code with the indicated
IPC spin limit. Zero still performs the ordinary final drain.
The [boot counters](spin/handoff.csv) subtract the two statistics
samples around all nine measured invocations. They include the shell
and other activity in the same interval. Compare them with the
[earlier counters](payload/handoff.csv) separately from the per-run
latency observations.

| Metric | old | scoped | 0 | 64 | 256 | 512 | 1,024 | 2,048 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Same CPU, two vCPUs | 3.36 | 3.34 | 3.03 | 3.02 | 3.02 | 3.02 | 3.02 | 3.01 |
| Independent, four vCPUs | 4.93 | 3.92 | 2.69 | 3.25 | 5.52 | 5.38 | 6.18 | 5.24 |
| Independent, eight vCPUs | 8.57 | 8.54 | 5.14 | 5.76 | 9.27 | 9.25 | 9.28 | 9.16 |
| Mixed IPC p99, four vCPUs | 38,203 | 43,539 | 32,003 | 33,789 | 115,946 | 62,998 | 49,042 | 100,934 |

Rates are in millions per billion guest ticks. The [same-CPU
loss](spin/solo.csv) survived every budget with no background churn.
The [mixed tail](spin/contend.csv) responded very differently. At four
CPUs, one 256-iteration boot hit 2,681 polls out of 3,122 yet had a
median p99 of 129,320. Both 64-iteration boots hit fewer than 70 and
had p99 below 34,000. High hit counts alone do not establish that
spinning helps. The short fixed budget gave up over a third of the
independent rate. Test selecting the idle path based on actual handoff.

### A warm destination and a likely reply

The [192-boot comparison](nearby/solo.csv) repeats `laneold`, `lanenew`
and `lane256` as `nearold`, `nearmain` and `nearbase`. All changes
below start with `nearbase`. Compare the same-CPU pair with
[independent pairs](nearby/channels.csv) and [the shared Echo
server](nearby/contend.csv).

| Candidate | Change | Same CPU rate | Two-CPU cross rate | Four-CPU mixed p99 |
| --- | --- | ---: | ---: | ---: |
| nearold | Before process coverage | 3.390 | 2.821 | 35,961 |
| nearmain | Scoped, generic message copies | 3.349 | 2.665 | 38,492 |
| nearbase | All messages use fixed-size word moves | 2.954 | 3.268 | 122,891 |
| bytecopy | Byte moves for all messages | 2.994 | 3.233 | 100,207 |
| hotchunks | Inline short copy for a waiter last on this CPU | 3.366 | 3.250 | 56,000 |
| hotcalls | Generic assignment for the same case | 3.339 | 3.070 | 65,857 |
| wakepoll | Poll only immediately after waking a peer | 2.993 | 3.343 | 29,509 |
| wakechunks | Combine hotchunks and wakepoll | 3.320 | 3.110 | 36,232 |

The CPU is a locality hint. Resolve the waiter under its endpoint
claim and copy the same bytes either way. The next scheduler choice
can place it elsewhere. At eight CPUs under [interference](nearby/interference.csv)
`hotcalls` delivered 5.90 million against the original 4.97 million.
At four CPUs under mixed traffic, [polling after a wake](nearby/handoff.csv)
reduced the average count to 15–16 polls per invocation. The two-CPU
mixed IPC interval still rose from 1.66 to 1.97 million. A server that
is already running can reply promptly without a wake.

### Outstanding work at the destination

The [252-boot comparison](peer/channels.csv) uses the original
`returnold`, scoped `returnbase` and hot local assignment with polling
on a wake (`designated`). `callsmall` also removes the full contiguous
submission specialization. The last three variants retain that
specialization. They park when the destination has queued messages,
any outstanding calls, or at least a ringful of queued messages
respectively. Read the hint while the destination claim is held,
before delivering the new batch. Delivery, blocking and the last
drain do not depend on it.

| Variant | Cross rate, 2 | Cross rate, 8 | Mixed interval, 2 | Mixed p99, 4 | RPC p99 beside churn, 8 |
| --- | ---: | ---: | ---: | ---: | ---: |
| returnold | 2.84 | 8.45 | 1.70 | 40,100 | 11,686 |
| returnbase | 2.64 | 7.76 | 1.87 | 37,078 | 10,298 |
| designated | 3.21 | 9.35 | 1.84 | 39,240 | 8,754 |
| callsmall | 3.35 | 8.94 | 2.14 | 31,295 | 8,677 |
| queuedidle | 3.36 | 9.21 | 2.01 | 61,802 | 8,748 |
| activeidle | 3.36 | 9.27 | 2.09 | 27,702 | 8,588 |
| depthidle | 3.26 | 9.30 | 1.63 | 96,804 | 8,673 |

Rates are in millions per billion guest ticks. Intervals are in millions
of ticks and tails in ticks. The [mixed results](peer/contend.csv)
show why a single threshold is difficult to pick. Waiting for a full
ring restored the two-CPU interval and lost much of the four-CPU
tail improvement. [Interference](peer/interference.csv) and [wake
counts](peer/handoff.csv) isolate the independent case.

### Feedback or a direct observation

Another [192 boots](feedback/channels.csv) hold the payload moves
constant after `flexbase`. `flexold`, `flexbase` and `flexactive` repeat
`returnold`, `returnbase` and `activeidle`. The three `credit` candidates
keep one counter per CPU. After a miss they sample one in 4, 16 or 64
subsequent idle paths without a direct handoff. A hit restores the full
budget. `mixedidle` parks only if the first and last outstanding calls
have different origins. `queuedmix` also requires unread mail.

| Build | Mixed interval, 2 | Mixed p99, 4 | Cross rate, 8 | RPC p99 beside churn, 8 |
| --- | ---: | ---: | ---: | ---: |
| flexold | 1.65 | 39,135 | 8.57 | 11,667 |
| flexbase | 1.86 | 39,538 | 8.30 | 9,783 |
| flexactive | 1.80 | 28,503 | 9.21 | 8,547 |
| credit4 | 1.54 | 109,964 | 9.23 | 8,627 |
| credit16 | 2.06 | 141,376 | 9.22 | 8,691 |
| credit64 | 1.58 | 56,837 | 8.64 | 9,882 |
| mixedidle | 1.54 | 54,093 | 9.22 | 8,670 |
| queuedmix | 1.86 | 71,284 | 9.31 | 8,795 |

The [mixed tail](feedback/contend.csv) on four CPUs remains sensitive
to the budget. [A hit](feedback/handoff.csv) can lead to another full
poll on a busy server. The outstanding list is already owned by the
route and tests one pointer. It needs no sampling counter, extra
ownership or inspection of remote senders. Repeat this choice against
both baselines. In particular, its two-CPU mixed intervals were 22.5%
and 9.4% longer than the global control in the two screening series.
Check [same-CPU progress](feedback/interference.csv) independently.

### Full workload check before selection

[270 KVM boots](best/channels.csv) repeat the global control
(`oldscope`), the process-scoped kernel (`earlyscope`) and the local
assignment plus outstanding-call hint (`c2best`). This series uses the
same [extended archive](lifetime.md) and drivers for all three.
Each rate is in millions of requests per billion guest ticks.
Read each cell as global / scoped / candidate. Each topology includes
four boots per kernel for timings and one for each of two lock profiles.

| Workload | 2 CPUs | 4 CPUs | 8 CPUs |
| --- | ---: | ---: | ---: |
| Independent rate | 2.80 / 2.68 / 3.37 | 4.01 / 4.31 / 6.48 | 8.29 / 8.39 / 9.30 |
| With grants | 1.43 / 1.43 / 1.56 | 2.08 / 2.46 / 2.70 | 4.33 / 4.36 / 4.64 |
| [Fan-in rate](best/fanin.csv) | 0.92 / 0.85 / 1.14 | 1.14 / 1.33 / 0.85 | 0.67 / 0.67 / 0.70 |
| [Mixed interval](best/contend.csv), millions | 1.68 / 1.87 / 1.91 | 4.31 / 4.39 / 3.52 | 8.57 / 8.54 / 7.99 |
| Mixed p99 | 21,522 / 16,304 / 20,893 | 41,363 / 42,072 / 28,525 | 74,246 / 72,712 / 66,567 |
| [Echo and tmpfs](best/streams.csv), millions | 12.24 / 12.10 / 11.81 | 12.39 / 12.13 / 11.89 | 12.77 / 12.41 / 12.46 |
| [RPC p99 during churn](best/interference.csv) | 5,241 / 5,091 / 6,164 | 10,757 / 9,674 / 6,673 | 14,132 / 9,894 / 8,663 |

Reject the blanket hint. Four-CPU fan-in lost all four pairs against
both controls. Each client offers four messages at a time. Three
clients fit in one receiver ring and a prior active request is a poor
reason to pay for a halt and interrupt. The median fell 36.0% below
the earlier 1.33 million high. In the [mixed workload](best/handoff.csv)
two-CPU idle polls fell from roughly 1,100 to 34 per boot. Most polls
used to admit work. The [isolated two-CPU pair](best/solo.csv) also
lost tail latency with no competition for the receiver. Check both
a capacity hint and a lower poll limit under pressure. Keep the four
boot controls even if the next screen improves one metric.

### Ring pressure screen and deletion review

[240 boots](saturation/fanin.csv) check the small-batch explanation.
`stageold`, `stagescope` and `stageactive` repeat the three controls.
`ringsum` parks only when calls are already active and the queued
records plus this batch reach ring capacity. `ringover` parks above
capacity. `ringtwo` requires different outstanding origins and a
combined depth at least as large as the ring. `ringfull` uses the old
queue size alone. The last three use the `ringsum` test and a second
poll budget instead of immediate park.

| Build | Four-CPU fan-in rate | Mixed p99, 2 | Mixed p99, 4 | Local pair p99, 2 |
| --- | ---: | ---: | ---: | ---: |
| stageold | 1.26 | 19,372 | 36,990 | 4,752 |
| stagescope | 1.29 | 16,818 | 36,826 | 4,791 |
| stageactive | 0.88 | 21,545 | 30,424 | 6,176 |
| ringsum | 1.26 | 18,337 | 28,793 | 5,263 |
| ringover | 1.26 | 14,087 | 90,556 | 4,823 |
| ringtwo | 1.30 | 22,085 | 74,987 | 6,024 |
| ringfull | 1.48 | 14,725 | 91,644 | 6,144 |
| ring64 | 1.47 | 24,297 | 29,242 | 6,186 |
| ring128 | 1.40 | 19,531 | 36,555 | 6,147 |
| ring192 | 1.29 | 13,957 | 36,167 | 4,797 |

Rates are millions per billion guest ticks, tails in ticks.
Avoiding the early park restored fan-in. The [mixed tails](saturation/contend.csv)
move in both directions. Even the last candidate, which looks good by
these medians, lost four-CPU [isolated RPC throughput](saturation/solo.csv)
against the original by 14.5%. Its eight-CPU [cross rate](saturation/channels.csv)
was 9.29 million. That is within 1% of the other copy candidates.
[Poll counts](saturation/handoff.csv) include the shell and controller.

Apply [ADR-0011](../../adrs/0011-simplicity.md). Drop the second budget,
backlog state, queue-depth heuristics, CPU-sensitive copies and full-ring
copy branch. Keep their patches with the measurements. The next comparisons
remove the previous destination cache, pre-admission lookups and
overlapping retry limits individually. Test a single general copy
implementation separately. No ring pattern or CPU count selects a policy.

## Removing a test-only operation from the writer

The only two callers of `TaskGuard::try_acquire` were allocation
assertions in the [host IPC fixture](../../../tests/host/ipc.cpp).
The production scheduler always queues. The fixture now fails on
entry to the existing wait callback while checking that allocation
can take the writer immediately. This tests both a busy ticket and
a conflicting participant. The CPU must still service translation
requests while waiting in the kernel. The conditional ticket operations
on VM and handle locks have production callers.

[90 boots](writer/lifegroup.csv) compare the old packed queue with
the existing blocking ticket queue. The latter uses independent
issued and serving counters. Release is a store. In this build,
`llvm-size` text went from 110,566 to 109,494 bytes. Counting instruction
lines beginning with a lock prefix in the entire disassembly gave 151
and 127. These are static counts. The four-CPU rate in this screen fell
from 376,728 to 343,224. Both pairs were slower. A change in the
instruction count alone cannot establish a speedup.

The new closure record uses the `XCSCOPE` signature and seven counters.
Each writer ticket corresponds to one initial closure. Additional
covered owners count as extensions. The historical reader recognizes
the two `XCDRAIN` layouts and fills the missing counter when exporting
new recordings. Archived drivers remain paired with their original
profiles.

### Writer queue decision

Repeat the release control as `pairqueue`, the simple blocking queue
as `plainqueue`, and a version that isolates issued and serving on
two cache lines as `apartqueue`. The packed control's kernel, driver
and release image match the first control byte for byte. All three
new [profiles](counters/locks.csv) use the new scope format. [198
boots](counters/lifegroup.csv) include four timing boots per build
and topology. Every rate below counts complete lifetimes per billion
ticks. Use the middle of the 36 runs in each cell.

| CPUs | Packed | Blocking | Separate lines |
| ---: | ---: | ---: | ---: |
| 2 | 237,069 | 243,603 | 239,782 |
| 4 | 380,820 | 380,830 | 380,678 |
| 8 | 302,992 | 304,448 | 354,371 |

The four-CPU deficit fell from 8.9% to a tie. In two pairs the
blocking queue lost and in the other two it won. The earlier lower
[grant rate](writer/channels.csv) also [reversed](counters/channels.csv).
The four-CPU [interference p99](counters/interference.csv) remained
higher in three pairs, 11,743 against 9,608. The [wake and route
counts](counters/handoff.csv) include work from the controller.
These runs change the release instruction and code placement together.
Recheck interference after reducing the number of tickets taken.
The [two-CPU migration interval](counters/transfer.csv) returned to
within 1% of the packed control.

Separate lines improved the busiest eight-CPU lifetime test by 16.4%
over the blocking queue. They reduced the two-CPU grant rate by 17.2%
and increased the four-CPU [mixed IPC interval](counters/contend.csv)
by 19.1%. The simple blocking queue is already used for other
unconditional locks. Keep it and revisit the cost of the critical
sections. The migration and lifetime experiments remove acquisitions
at their source.
