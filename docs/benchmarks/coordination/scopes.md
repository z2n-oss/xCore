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
