# Retiring sparse mappings

## Who can reuse a page

The VM owner validates a complete edit under its address-space lock.
It detaches PTEs and holds their private frames and empty page tables in
a single [retirement object](../../../../kernel/vm/tables.hpp). The
writer publishes one invalidation to the CPUs still using this root,
then edits the mapping index while they work. An empty reservation
sends nothing. A non-leaf edit requires a full translation flush.
The destructor waits for each target to acknowledge or leave before
dropping references. Only the writer needs the target count. The
address space no longer stores this intermediate result.

The bound is **70 detached references** on the writer's stack. It covers
any consecutive 64 leaves and six ancestors even across a 512 GiB
boundary. A much larger sparse range can also fit. At the first overflow,
stop readers once under the same VM lock, then return full allocator words.
The caller cannot run the walk again on an unfinished batch. Shared
objects stay pinned through cancellation. A COW replacement still
withdraws the old page and retires its translations before making a
different frame writable. Overlap never permits reuse before that point.

Physical arenas remain CPU-owned. The pressure test sums other arenas
only if local stock falls to the reserve. Empty arenas can borrow from
peers. Slabs return their final page immediately. The last shared-region
reference returns its sparse index and pages. Regions publish complete
nodes under their own writer guard and readers retain the region.
The earlier [arena and cache comparison](../../README.md#frame-ownership-and-typed-pools)
found no consistent benefit from hoarding frames. C5 adds no cache,
per-page wait queue, retained backing allocation or periodic collector.

## Experiments

Use the [pinned KVM procedure](../../baselines.md). Each boot has nine
measured runs after warmup. Reverse the order between boots. Compare
[builds](builds.csv) with identical drivers and boot archives. Keep
[probe totals](locks.csv) from separate kernels out of timing results.

| Variant | Change |
| --- | --- |
| length | C4 plus the guest workload. Drain resident CPUs before editing a populated range longer than 64 pages. |
| retained | Bound deferral by actual reference count. Use the entire buffer again after overflow. |
| local | Also keep the published target count local to the edit. |
| chunk | After overflow, release complete allocator words and carry the six excess references into the next batch. |

The [guest](../../../../user/bench/vm/vmparallel.cpp) remaps the same
4 MiB range 128 times. Threads on every CPU check zero fill and tagged
writes at two pages in different tables. The occupied leaves alternate
so a stale interior translation can cross an address reuse. Check
shootdown accounting as well as values.

[TLB probes](tlb.csv) include boot and three runs. At eight CPUs the
length test issued 434 drains to 3,027 targets plus 21 normal requests
to 126 targets. With retention the 455 normal requests included 434
full flushes and reached 3,155 targets. Both used 455 APIC commands.
The writer spent 530,730 TSC ticks waiting for departures plus 3,674
on normal requests before the change and 212,922 waiting for normal
requests afterwards. A command can address several peers. These counts
include unrelated work and the probes influence absolute latency.

## Two regressions that changed the design

**Frame return.** The [control runs](controls.csv) showed a mixed
two-CPU p99 of 9,526 ticks for length, 11,109 for retained and 12,255
for local. The mixed-frame algorithm groups owners using one 64-bit
word of positions. Continuously filling all 70 slots forced a second
grouping and lock pass for each trailing six. The tail loss varied
between boots. The extra contention persisted. The
[repair](repair/reclaim.csv) returns a full word at overflow and
carries the six remaining references forward once.

| vCPUs | Queued frame locks, length / local / chunk | Mixed p99, length / local / chunk |
| ---: | ---: | ---: |
| 2 | 368 / 1,667 / 339 | 9,518 / 9,518 / 9,154 |
| 4 | 1,154 / 3,182 / 1,194 | 10,317 / 10,274 / 9,758 |
| 8 | 2,601 / 5,653 / 2,814 | 15,484 / 14,361 / 13,991 |

**Sparse traversal.** On two CPUs all four additional pairs improved
elapsed time but worsened the unmap tail. Median p50 fell from 7,543 to
6,639 ticks while p99 rose from 7,780 to 8,386. The earlier drain could
launch before the walk was over. The new request depends on knowing
every detached link. Both variants scanned the remaining empty slots
even after seeing every populated leaf.

Use the [existing occupancy count](../../README.md#page-table-reclamation)
in the incoming link as an upper bound. Finding that many live entries
proves the rest of the table is empty, even for a partial range. Stop
at the end of the requested interval if it comes first. The first
experiment, **occupied**, applied this to erasure. **Track** uses the
same walk for permission changes and COW copies. There is no new
metadata and no decision based on density, observer count or address
distribution. A lone entry near the last slot can still require a full
table scan.

## Independence checks

The [selected traversal comparison](select/holes.csv) at 2/4/8 CPUs
reduced sparse elapsed time by 21.9/22.4/23.8% and typical p99 by
19.8/33.7/29.7% against length. Both boots improved both measures at
each CPU count. [Diagnostics](leaf-tlb.csv) confirm one normal request
per sparse retirement, including the non-leaf flush. A separate
5/7-CPU series on a rotated host mapping improved elapsed by 20.1/26.6%
and p99 by 25.2/30.6%. The five-CPU shootdown control went the other
way. It measures a single page permission change with no detachments.

Investigate this control separately. The [repeat probes](repeat-tlb.csv)
showed zero departures in the acknowledgement path. The time remaining
after the area edit still depended on the slowest peer. At five CPUs,
track took 36.6% longer in a four-boot repeat. At seven it took 37.9%
longer. Repeating with both an earlier variant and one common walk
reversed the elapsed differences to 27.0% and 5.6% faster. The
four-CPU tail moved in the other direction. Neither the leaf count
nor the retirement overflow explains this variation. APIC command
counts and complete acknowledgements rule out missing delivery in
those runs. The [single-page history](../../README.md#translation-invalidation)
also shows a wide range between boots. Preserve both directions. KVM
measurements alone cannot separate guest cache effects from host
descheduling of a target.

Use `python3 scripts/baselines.py --stage Traversal --paired length`
for per-metric historical comparisons. At eight CPUs track delivered
683,305 thread lifetimes per billion TSC ticks, up 8.8% from length,
0.25% below the earlier retirement series and 2.0% below the historical
best. A busy late starter can miss the complete measurement window.
One eight-CPU occupied run started CPU 7 after the fastest lane finished.
Its first join took 14,076 ticks. Keep the failed boot separately and
repeat that whole boot. Never pool the incomplete series.

## Keep one walk

Remove the separate single-leaf branch. With the occupancy bound, one
path handles a single leaf, a partial table or a run of sparse tables.
On this build `PageTable::change` shrinks from 1,319 to 866 bytes. The
four-way comparison (`walk` in [controls](controls.csv)) took 192 KVM
boots. [Final selection](result/holes.csv) adds 180 including separate
lock runs. Reuse the same driver and guest archive. Against length,
**unified** produced the following median changes.

| vCPUs | Sparse elapsed | Sparse p99 | Mixed return p99 | Last shared reference p99 | Thread rate |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | −21.1% | −14.2% | −7.7% | −19.3% | +9.7% |
| 4 | −22.0% | −29.3% | −5.9% | −17.0% | +10.7% |
| 8 | −26.8% | −43.3% | −7.1% | −20.8% | +10.2% |

The [frame results](result/reclaim.csv) include a 3.2% short p99 increase
on four CPUs, down from 27.3% with the single-leaf branch. Eight-CPU dense
return p99 was 12,501 ticks, down 0.6% from length but 7.3% above Traversal
and 25.5% above the fastest local control. The local control paid for
that dense result with extra mixed lock passes. Eight-CPU mixed p99
remains 6.1% above the best band comparison. A separate single-leaf
path did better on some dense samples, but also lost the four-CPU
shootdown comparison. The [no-change](result/unchanged.csv) controls
still issue no TLB requests. On five and seven CPUs the empty unmap
itself costs about 22 extra ticks, including the tracked path and
retirement bookkeeping. Keep the bounded stack and one walk.

[Thread rate](result/lifegroup.csv) on eight CPUs reached 690,449,
1.05% above Traversal and 0.97% below the strongest earlier series.
Two incomplete boots are archived with the late CPU (4 then 7) and
first join (13,044 then 13,752 ticks). [Receiver throughput](result/workers.csv)
lost 3.3% against length and 5.1% against Traversal at eight CPUs.
Two-CPU receiver p99 varied across pairs and was 27.2% higher overall.
The guest never edits a page table in that timed request loop.
Recheck the placement and timer controls with the same clients in C6.
Use `python3 scripts/baselines.py --stage Walk --paired length`
to inspect previous and best comparisons.
