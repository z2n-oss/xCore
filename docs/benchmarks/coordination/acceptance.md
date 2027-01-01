# IPC acceptance under variable load

Use [the baseline policy](../baselines.md#independent-validation-and-deletion).
The three traces below were frozen before the [reply design](simplification.md#encoding-reply-scope)
was selected. They now serve as regression tests. A revision informed
by these measurements needs a different independent check.

## Inputs

Run the [native client](../../../user/bench/ipc/holdout.cpp) as
`holdout a`, `holdout b` or `holdout c`. Each lane has a client and a
private listener. All clients can also use the same public listener on
CPU 0. Each complete group of 16 submissions exercises every width
from 1 through 16 once, with a different starting position across lanes.
The [trace](../../../user/bench/ipc/holdout_trace.hpp) defines CPU
placement, offered work and destination for each request. Each client
checks exactly one result per slot, including message and ticket identity.
Only explicit busy completions can be retried.

| Trace | Traffic | Timing rows |
| --- | --- | --- |
| A | Occasional shared batches among mostly private exchanges | [Private handoffs](holdout/holdout_a.csv) |
| B | Different shares per client, mixed destinations in a single submission | [Interleaved destinations](holdout/holdout_b.csv) |
| C | Repeated fan-in bursts with more runnable work than CPUs | [Bursts](holdout/holdout_c.csv) |

The controller measures from release to completion on the same CPU.
Keep setup, warmup, sorting and teardown outside the interval. Rates
are completed requests per billion guest TSC ticks. The percentiles
describe entire batches. A [lane](holdout/holdout_lanes.csv) reports
how much work it finished before observing the first completion of
another lane or its own. The minimum such fraction in parts per million
is `early_ppm`. The ratio of slowest to fastest lane rate in the same
units is `fairness_ppm`. The two measure different aspects of progress.
All lanes must finish. A Python [decoder](../../../scripts/holdout.py)
reconstructs placements and work counts independently and checks each
serial record against the timing and resource snapshots.

## First acceptance study

Use QEMU 11.2.0, q35, KVM, host CPU, 256 MiB and the prefix of
`0 2 4 6 8 10 1 3` for 3, 5 and 7 vCPUs. The host has six physical
cores with adjacent even and odd siblings. The seventh vCPU shares a
core with CPU 0. The firmware is `/usr/share/edk2/x64/OVMF.4m.fd`
with SHA-256 `8985ccc0468b62b941acc9162a9088f28b9d5679fffb6c4f31e828d6442b0476`.
The frozen design has SHA-256
`74d08738760974af0ccbb8561ca086bb2f9db7f63d57dad409a89cbd88f9c682`.

| Capture | Kernel |
| --- | --- |
| basehold | Preceding scoped implementation with destination hints |
| holdchosen | Frozen keyloop candidate |
| globalhold | Earlier global writer, matching legacy lock decoder |
| callhold | Caller-only admission with the same copy implementation |
| foldhold | Inline the single remaining port lookup helper in keyloop |

The accepted predecessor in both the confirmation and the new workload
ledger entries has the same kernel bytes as the earlier plainqueue
checkpoint (SHA-256 prefix `cddf6587bc76`). All guest archives and
release drivers within the study match byte for byte.
Overlay the guest and driver changes on each kernel. Use the existing
[comparison procedure](../stabilization/README.md#comparing-two-builds)
with these arguments for fresh captures in table order.

```sh
python3 scripts/compare.py "$@" --pin 0 2 4 6 8 10 1 3 --cpus 3 5 7 \
  --tags a b c d --timings holdout_a holdout_b holdout_c \
  --locks holdout_a holdout_b holdout_c
python3 scripts/summarize.py "$@" --export "$output"
```

Each of 180 release boots has one warmup and nine measurements.
[Lock records](holdout/locks.csv) and [drains](holdout/drain.csv)
come from 45 separate instrumented boots, three invocations each.
[Handoff counts](holdout/handoff.csv) are deltas over the nine measured
invocations. [Paired medians](holdout/holdout_pairs.csv) retain the
direction for every boot pair and the pooled median. Each metric has
its own best control.

The first attempt at a lock profile compared free pages before the
first program launch with the end of the third run. It failed with
52,084 and 52,083 free pages on the preceding build. Preserve that
failure in the local `hold-cold` archive. Sample after the first
launch and after the third for all profiles. This matches the timing
driver's warmed resource check. The three completed timing boots had
identical images, inputs and drivers and were reused. All 225 boots
passed the warmed checks. The complete capture manifest has SHA-256
`bd1ee4906d76ee5d86f4b7f46de9039a1dd77aa6a6fd11fdd1b7e7896af1fffe`.

## Decision

Reopen the candidate. Against basehold the rate rose 3.5%, 9.4%
and 13.7% for A and 19.0%, 4.0% and 3.2% for C. B rose 17.1% at
three CPUs, then fell 6.1% and 7.4% at five and seven CPUs. Batch
p99 grew 6.1% and 8.0% there. Minimum early progress declined in all
four pairs on both larger configurations. At three CPUs C lost 3.6%
in rate balance in all four pairs despite faster overall completion.
At seven CPUs C's slowest lane p99 was 12.4% worse than the global
control. Its early progress fell from roughly 10% to 5%.

The B profiles at five and seven CPUs show writer acquisitions rising
from 3,102 to 3,839 and from 5,106 to 6,057. Failed endpoint claims
fell from 4,866 to 2,881 and from 4,405 to 2,956. A smaller number
of failed claims can reflect earlier fallback. Separate the retry
policy from the ownership model before accepting either. Compare the
old retry bounds, waiting for an actual writer release, avoiding a
known ineligible attempt and admitting all peers of a mixed prefix.
Keep the same delivery loop and resource checks across those designs.

## Why the mixed prefix queued

[168 further boots](reopen/holdout_b.csv) use two orders and separate
profiles of B and C. All seven builds run the original guest. Compare
each mechanism against `mixedstart`, the frozen candidate. The
preceding kernel is `mixedprev`. A reporting guard for an empty
population was added to the test after the freeze. It changes the
guest ELF by 16 text bytes and runs after the last timed sample.
Keep the original bytes for every comparison in this series.

| Implementation | Change | B rate in millions at 3 / 5 / 7 CPUs | B writer tickets at 5 / 7 CPUs |
| --- | --- | --- | --- |
| mixedprev | Preceding scoped writer | 1.89 / 1.81 / 1.73 | 3,120 / 5,122 |
| mixedstart | Admission with one bound | 2.11 / 1.70 / 1.65 | 4,119 / 5,972 |
| widephase | Restore separate refusal and conflict limits | 2.10 / 1.82 / 1.64 | 3,144 / 5,093 |
| oneturn | On initial refusal, observe the current writer release once | 1.85 / 1.73 / 1.79 | 3,238 / 5,152 |
| skiptry | Go straight to the writer for a known ineligible prefix | 2.13 / 1.74 / 1.76 | 4,206 / 6,062 |
| claimmix | Claim each involved endpoint once and use common per-entry delivery | 2.24 / 2.38 / 1.95 | 2,370 / 2,895 |
| mixturn | Add the release wait to claimmix | 2.25 / 2.03 / 1.91 | 1,896 / 2,477 |

The separate refusal limit restored earlier ticket counts but left
the seven-CPU loss. A writer also excludes unrelated clients of its
peers while it discovers and commits a mixed batch. Allowing
per-endpoint delivery removed much of this serialization. At seven
CPUs B's [queued tickets](reopen/locks.csv) fell from 4,507 to
1,620 and total ticket wait fell from 31.8 to 12.1 million ticks.
The [batch p99](reopen/holdout_b.csv) fell from 53,932 to 47,092.
Endpoint claim conflicts rose from 2,263 to 69,780 and minimum early
progress remained below mixedprev. At five CPUs C's p99 grew by 19%
against mixedprev when waiting for the writer was added to claimmix.
Do not add the extra wait. Inspect the repeated work within admission.

The group trial holds a bounded array of scoped claims. Resolve and
protect peers before publishing anything. The ordinary per-entry loop
applies both to a fully claimed set and to a writer. Mixed attachments
still require the ordered handle transaction. A failed attempt cannot
leave an accepted prefix behind. Preserve the existing contiguous
publication for a uniform batch. Compare going to the writer on the
first conflict, resolving each port just once, extending coverage for a
whole set and acquiring the caller first.

## Order of endpoint acquisition

[231 KVM boots](setscan/holdout_b.csv) use three timing pairs over
A, B and C and separate [profiles](setscan/locks.csv) of B and C.
The direct controls repeat the previous kernel, keyloop and claimmix.
Grouped delivery still needs the sender's lock to reserve a completion
and each receiver's lock to append messages. A first conflict can
happen after acquiring several earlier peers. Test the following
choices in isolation.

| Variant | Mechanism | B rate at 5 / 7 CPUs, millions | B p99 | B early progress, % |
| --- | --- | --- | --- | --- |
| setprev | Preceding implementation | 1.75 / 1.69 | 31,004 / 52,602 | 68 / 84 |
| setstart | Keyloop | 1.73 / 1.64 | 32,702 / 52,880 | 65 / 80 |
| sethold | Grouped delivery, caller last | 1.87 / 1.75 | 32,570 / 52,488 | 72 / 80 |
| singleset | Go to the writer at the first failed group claim | 1.93 / 1.70 | 29,746 / 53,268 | 63 / 81 |
| resolvedset | Keep a destination for each entry during the attempt | 1.89 / 1.76 | 32,300 / 52,436 | 74 / 80 |
| unitedset | Compute a combined set before acquiring any peers | 2.07 / 1.96 | 30,142 / 49,516 | 73 / 85 |
| frontset | Claim the caller first | 2.17 / 1.90 | 29,342 / 49,116 | 77 / 85 |

Reject the per-entry destination array. It removes one lookup at the
cost of 256 stack bytes, a second submission interface and a 24% rate
loss against sethold for [C](setscan/holdout_c.csv) at three CPUs.
The combined publication adds another pass and loses 23% on that
workload. Falling back on the first conflict raises seven-CPU writer
wait from 8.5 to 28.1 million ticks in B. The caller-first version
protects the queue needed for all entries before trying to acquire
peers. It saves no fields and needs no second plan. It improves B on
five and seven CPUs in all three pairs against sethold. Keep checking
the cost of failed claims and fairness.

### Why inspect the scheduler

Seven-CPU C exposes a longer wait than its aggregate p99 suggests.
In the [first group trial](reopen/holdout_lanes.csv), two lanes on
which either the client or the private listener shares the controller's
CPU had p99s of roughly 770,000 and 790,000 ticks. Other lanes were
between 51,000 and 55,000. The controller can keep submitting replies
and obtaining new work before blocking. An immediately satisfied wait
then retains the current assignment. Test whether a ready peer needs a
turn at this scheduling point. Compare both writers and both group
orders. Record switches and each lane's progress. Keep the scheduling
decision separate from IPC authority and batch semantics.

For group and ordered delivery, the individual wake path calls
`Thread::unblock`. Only the contiguous handoff calls `resume_peer`.
The local and remote IPC handoff counters omit those individual wakes.
Use total switches to compare scheduling work.

## Runnable peers and immediate waits

[270 timing boots](turns/holdout_c.csv) compare a voluntary rotation
when a blocking event wait succeeds immediately and other work is
runnable. The scheduling decision is made after leaving all IPC claims.
An operation that blocked or switched away has already yielded. Preserve
the notification owed to each remote CPU and never run the operation
twice. A flush and a zero-timeout query do not promise a blocking wait.

| Pair | Admission | Seven-CPU C rate in millions | Worst lane p99 | Early progress, % |
| --- | --- | --- | --- | --- |
| prevready → cedeprev | Preceding scoped implementation | 1.90 → 1.64 | 715,024 → 85,750 | 6 → 68 |
| startready → basecede | Keyloop | 1.89 → 1.71 | 739,354 → 82,426 | 5 → 68 |
| setready → cede | Group, caller last | 1.98 → 1.70 | 761,276 → 81,176 | 5 → 68 |
| firstready → frontcede | Group, caller first | 1.98 → 1.73 | 773,238 → 82,086 | 5 → 68 |

In the fourth pair the slowest-to-fastest rate ratio rose from 61%
to 83%. [Switches](turns/handoff.csv) grew from 4,046 to 4,882 per
invocation. At five CPUs the worst p99 fell from 205,446 to 54,570.
At three CPUs the rate fell from 2.18 to 1.63 million. `cedemore`
also rotates on nonblocking operations. It produces similar switches
and tail costs to cede at seven CPUs. Avoid changing the semantics
of nonblocking operations. The `delivered` control shares the token
check and completion helper across both paths without voluntary
rotation. Keep watching its [mixed routing](turns/holdout_b.csv) costs.

The current FIFO rotation goes through the kernel page table when
switching processes. A blocking transfer already tries a direct switch
while the outgoing assignment is still resident and the destination
VM can be locked immediately. Test sharing this code. Also compare a
turn for peers already runnable on entry with a turn including newly
awakened tasks. These choices require no queue-depth thresholds.

## Cost of cross-process rotation

[270 boots](direct/holdout_c.csv) repeat the seven-CPU tail reduction
and separate the page-table switch from the turn policy. The prefixes
`prevmove`, `startmove` and `firstmove` repeat the preceding writer,
keyloop and caller-first group control. `frontmove` yields on successful
waits with runnable work. `rootdirect` and `rootcede` reuse the direct
VM switch after ordinary rotation without and with that yield.
`oldready` and `rootready` consider only ready or posted work present
on entry. `delivermove` repeats the common completion code. `minimalset`
also folds the port helper and shares the credit check.

| Five-CPU C | Million requests per billion ticks | Worst p99 | Minimum early share | [Switches per run](direct/handoff.csv) |
| --- | ---: | ---: | ---: | ---: |
| firstmove | 2.30 | 219,358 | 23% | 2,924 |
| frontmove | 1.89 | 55,586 | 69% | 3,680 |
| rootcede | 1.92 | 56,004 | 69% | 3,667 |
| oldready | 2.08 | 58,964 | 58% | 3,357 |
| rootready | 2.07 | 56,622 | 59% | 3,361 |

At seven CPUs oldready and rootready still cost roughly 14% in rate
against firstmove. The benefit of the direct switch alone is small.
A queued cross-CPU post is not yet a member of the local runnable FIFO.
Compare a decision based only on already admitted peers. This also
avoids reading the remote producer's cache line at entry.

## Turn decisions at admission

[216 timing boots](admitted/holdout_c.csv) keep the placement and
measurements of the preceding study. `queuedprev`, `queuednone`,
`queuedpost` and `queuedroot` replay prevmove, firstmove, oldready
and rootready. `fifo` and `fifoactivate` use only the local FIFO on
entry, respectively without and with direct rotation. `queuedshared`
and `fpready` run minimalset without rotation and with FIFO turns plus
direct switching.

| C at seven CPUs | Rate in millions | p99 | Worst lane p99 | Minimum early share | Switches |
| --- | ---: | ---: | ---: | ---: | ---: |
| queuedprev | 1.86 | 125,114 | 727,594 | 5% | 3,852 |
| queuednone | 2.09 | 78,234 | 738,652 | 5% | 4,038 |
| queuedpost | 1.72 | 75,502 | 80,904 | 69% | 4,595 |
| fifo | 1.76 | 74,496 | 82,390 | 69% | 4,485 |
| fifoactivate | 1.70 | 75,552 | 81,592 | 67% | 4,476 |
| fpready | 1.74 | 74,632 | 80,758 | 68% | 4,478 |

Even without a separate post check the [switch count](admitted/handoff.csv)
grows by about 11% against queuednone. The worst lane completes a
typical batch at the 99th percentile in a ninth of its previous time.
The cost is real. A client waiting on a different task on the same
CPU needs time previously given to the shared listener.

### Repeated controls

Pool only matching release volume and driver hashes. Use paired
boot medians for directions and the median of all individual results
for values. The controls below recur across holdout, reopen, setscan,
turns, direct and admitted. Count only pairs that ran both builds.
An independent study becomes a regression test once it has informed
a change. These repetitions cannot re-establish independence.

| Seven-CPU B against the preceding scoped kernel | Pairs | Rate change and wins | p99 change and wins | Early share change and wins |
| --- | ---: | ---: | ---: | ---: |
| keyloop | 15 | −4.8%, 3 | +5.6%, 4 | −6.9%, 0 |
| claimmix | 8 | +4.0%, 5 | −0.9%, 4 | −4.7%, 0 |
| frontset | 12 | +1.7%, 6 | −0.5%, 4 | −3.6%, 1 |
| oldready | 6 | +3.7%, 5 | +5.1%, 1 | −2.4%, 1 |
| rootready | 6 | −4.5%, 2 | +13.9%, 0 | −4.6%, 1 |

For comparison, frontset at three and five CPUs gained 23.3% and
16.7% in B with 12 and 11 wins out of 12. It regained aggregate
throughput at seven CPUs but early progress still fell. In C at
seven CPUs, oldready improved p99 in all six pairs and reduced rate
in every one. Check competing endpoints and independent channels
before deciding whether a turn on every eligible wait is justified.

## Regular workloads and handoffs

[408 KVM boots](population/channels.csv) repeat the eight regular timing
workloads twice on two, four and eight CPUs with separate contention
profiles. The four controls replay the preceding scoped kernel, keyloop,
frontset and minimalset. The rotation trials replay oldready, fifo,
fifoactivate and fpready. Use the same guest and driver as the first
acceptance study.

| Capture | Four-CPU IPC p99 | Successful idle polls / attempts | Queued messages | Eight-CPU IPC interval, millions of ticks | Eight-CPU IPC p99 |
| --- | ---: | ---: | ---: | ---: | ---: |
| priorall | 35,940 | 1,523 / 3,298 | 59,856 | 9.70 | 75,325 |
| plainall | 39,306 | 835 / 3,250 | 58,016 | 8.19 | 66,558 |
| firstall | 41,681 | 1,118 / 3,156 | 59,848 | 8.25 | 65,328 |
| sharedall | 43,915 | 548 / 3,397 | 58,032 | 8.37 | 69,026 |
| waitall | 44,746 | 107 / 3,157 | 73,457 | 9.17 | 78,441 |
| fifoall | 50,071 | 112 / 3,290 | 73,256 | 9.82 | 84,145 |
| activeall | 44,149 | 128 / 3,373 | 73,465 | 9.14 | 79,316 |
| cleanall | 42,984 | 110 / 3,431 | 73,664 | 9.53 | 81,670 |

[Elapsed time and p99](population/contend.csv) use the median of 18
runs. [Handoffs](population/handoff.csv) give the median totals per
nine-run boot. A voluntary turn changes when the receiver can return
to an empty inbox. The service gets fewer direct deliveries and
many fewer poll hits. Eight-CPU mixed service takes 11–19% longer
with a turn than on firstall. Four-CPU p99 had already risen before
adding rotation. Separate that effect from the cost of shorter turns.

## Resolving mixed destinations

[264 boots](roles/holdout_b.csv) cover three timing orders for A, B
and C with separate B and C profiles. `orderprev`, `orderstart`,
`orderfront` and `orderbase` repeat the same four controls as above.

| B at seven CPUs | Rate, millions | p99 | Minimum early progress | Writer acquisitions in profile | Failed claims in profile |
| --- | ---: | ---: | ---: | ---: | ---: |
| orderprev | 1.78 | 50,364 | 87% | 5,119 | 5,061 |
| orderstart | 1.64 | 54,208 | 79% | 5,967 | 2,608 |
| orderfront | 1.70 | 53,806 | 84% | 3,212 | 76,673 |
| orderbase | 1.77 | 51,002 | 83% | 3,129 | 75,571 |
| lazyorder | 1.76 | 51,754 | 82% | 3,326 | 71,518 |
| peerorder | 1.65 | 53,676 | 82% | 3,090 | 70,390 |
| planorder | 1.63 | 54,912 | 80% | 3,466 | 74,791 |
| shortorder | 1.72 | 52,760 | 83% | 3,083 | 77,933 |

Deferring the caller claim until the first reply or end of the prefix
(lazyorder) raised five-CPU B p99 from 29,434 to 33,056. Processing
the request claims before the reply claims (peerorder) and adding a
single reply coverage expansion (planorder) also cost throughput.
Skipping the owner lookup for an already covered reply (shortorder)
raised seven-CPU C p99 from 75,450 to 92,870. The number of failed
claims alone is a poor guide. Prefer one walk in submission order
with a caller claim and the shared validation and delivery operations.
Keep the preflight free of user-visible publication.

Isolate voluntary rotation from admission. Compare a blocking wait
that retains the current quantum, one that always yields to an admitted
peer on immediate success, and one that gives the current dispatch
one batch of service before yielding. Check the value of extra
per-CPU state across ordinary competition as well as bursts.

## A complete turn before rotating

[72 burst and mixed boots](rotation/holdout_c.csv) and [192 regular
boots](credits/contend.csv) use three orders. The four kernels in each
study have identical hashes across studies. The regular workload consists
of contention, fan-in, independent channels, lifetime interference and
Echo with tmpfs. Only contention has a separate lock profile.

| Burst kernel / regular kernel | Seven-CPU C rate, millions | Worst lane p99 | Early progress | Switches per nine runs | Mixed p99 at 4 / 8 CPUs |
| --- | ---: | ---: | ---: | ---: | ---: |
| turnprev / creditprev | 1.94 | 715,652 | 5% | 34,666 | 37,822 / 75,494 |
| turnnone / creditnone | 2.06 | 730,120 | 5% | 36,216 | 46,456 / 69,358 |
| justfifo / creditfifo | 1.76 | 82,506 | 69% | 40,367 | 38,362 / 81,498 |
| service / creditwork | 1.77 | 85,750 | 54% | 37,108 | 52,022 / 83,834 |

The controls are the preceding scoped kernel and minimalset. The third
row adds the FIFO turn to minimalset. The fourth clears a CPU-local
flag on dequeue. The first successful blocking wait with a competitor
sets the flag. A second such wait must yield if it too can complete
without blocking.

The flag recovered most of the extra [switches](rotation/handoff.csv).
It did little for the rate. In four-CPU contention its p99 rose in all
three pairs against the preceding version. Both rotation trials caused
more [queued deliveries](credits/handoff.csv) at eight CPUs. An event
wait gives an unreliable signal for the time owed to another runnable
thread. Retain the quantum and blocking rules in C2. Keep the verified
fairness problem open for scheduling and timer work. A general solution
needs to bound delay without requiring a particular service loop.

## Before independent confirmation

Freeze minimalset (release kernel SHA-256 prefix `86b7c131602b`) for
C2. It uses the reply key, common credit checks, caller-first group
claims and shared per-entry commit. Retain the earlier scoped kernel
and keyloop as controls. Include justfifo as a separate scheduling
study. A change informed by the independent trace requires a new
validation input. In parallel with this decision, isolate two C4
hypotheses on top of minimalset. Release the peer as soon as its
publication is complete and no wake is pending. Compare the intrusive
list of active requests against a target-owned index of origin credits.
Test both in isolation and together. Keep admission and endpoint
changes independently reversible.

## Independent placement and traffic

The second study had a sealed input design with SHA-256
`0dd2451988c424a6c92d6e9ceca94304652de74785489db67a0e47380982a1a6`.
Freeze the kernels before opening the workload. Use KVM, the same q35
machine and firmware, and the first 4, 6 and 8 logical CPUs from
`2 6 8 3 10 4 0 9`. CPUs 2 and 3 share a host core. CPUs 8 and 9
share another. Use the existing per-client completion, identity,
deadline and resource checks. Keep lone busy responses visible.
The [trace generator](../../../user/bench/ipc/holdout_trace.hpp) and
[host decoder](../../../scripts/holdout.py) independently compute the
placements and offered work. A particular input gives every lane the
same amount of work.

| Workload | Turns per lane | Requests per lane | Distribution |
| --- | ---: | ---: | --- |
| [D](independent/holdout_d.csv) | 192 | 516 | Mainly small batches, rotating the group using the shared listener |
| [E](independent/holdout_e.csv) | 224 | 2,408 | Large batches with alternating groups of four destinations |
| [F](independent/holdout_f.csv) | 256 | 2,048 | Different offsets into alternating narrow and wide phases |

Use the [comparison procedure](../stabilization/README.md#comparing-two-builds)
with the following arguments. Preserve capture order. The release study
records nine invocations after one warmup in each of four boot orders.
Only the first order adds three invocations of each lock profile.

```sh
python3 scripts/compare.py "$@" --pin 2 6 8 3 10 4 0 9 --cpus 4 6 8 \
  --tags a b c d --timings holdout_d holdout_e holdout_f \
  --locks holdout_d holdout_e holdout_f
python3 scripts/summarize.py "$@" --export "$output"
```

| Capture in order | Mechanism |
| --- | --- |
| checkprev | Accepted preceding scoped writer |
| checkmix | Frozen C2 candidate minimalset |
| checkflat | Keyloop without group admission |
| checkfifo | Separate voluntary FIFO turn on minimalset |
| checkshort | End peer ownership after delivery if there is no pending wake |
| checkindex | Target-owned occupancy bits for each origin and credit |
| checksplit | Both endpoint changes together |

The final three captures test C4 mechanisms on the frozen C2 candidate.
The C4 screen uses the same inputs and has no effect on C2 selection.
Compare those mechanisms to checkmix in isolation. Keep zero early
progress, individual pair directions and the strongest eligible control
for every metric. Do not combine the metrics into a score.

### Decision and remaining costs

All 315 boots passed, including the resource and per-lane checks.
The C++ trace and Python reconstruction agreed for 9,984 batches
and 72,984 requests across the nine inputs. Offline replay produced
the same tables. The raw manifest has SHA-256
`866366c771684bfd7b5f30fceed725746f6d3e00e2bdebb9be93d65d4d419c74`.
The sealed program omits the later defensive check for a zero
duration before printing. That check is after measurement. All seven
captures share the exact same guest program and host drivers. The
integrated release kernel matches checkmix byte for byte.

[Pooled changes and wins](independent/holdout_pairs.csv) below compare
checkmix with checkprev in CPU order 4, 6 and 8. Percentages express the
change in the raw metric. Parentheses count favorable boot medians out
of four.

| Trace | Rate | Batch p99 | Minimum progress before the first finisher |
| --- | --- | --- | --- |
| D | +1% (2), +4% (3), +6% (4) | +2% (3), −10% (3), −6% (3) | −1% (1), +3% (3), within 1% (2) |
| E | +7% (4), +10% (3), +6% (3) | +12% (2), +11% (2), +8% (1) | −3% (0), −20% (0), −17% (0) |
| F | +13% (4), +7% (3), +8% (4) | −15% (4), −7% (3), −55% (4) | −8% (0), −7% (1), −55% (0) |

Keep checkmix as the coordination checkpoint. It removes a global
writer from mixed delivery while preserving the same commit loop.
On eight-CPU E the [writer](independent/locks.csv) went from 4,482
acquisitions to 1,226, with 13.9 million wait ticks falling to 1.1
million. This comes with 69,581 failed route attempts against 3,361.
The rate rose from 1.97 to 2.10 million. The simpler checkflat reached
1.95 million with 5,479 writer acquisitions and 19.7 million wait
ticks. Keeping the writer everywhere would restore the serialization
that the mixed workload exposed.

The data confirm a scheduling cost. Faster uncontended clients finish
before a colocated peer has received comparable CPU time. On eight-CPU
F the pooled p99 fell from 307,588 to 139,118 while the worst lane
rose from 710,823 to 780,405. Checkfifo addressed that lane in every
pair, down to 84,355 with 70% early progress. It also dropped the rate
from 1.77 to 1.61 million. On E at eight CPUs it cut the worst lane
from 199,124 to 52,576 at a 13% rate cost against checkmix. This
matches the earlier [regular-load penalty](#regular-workloads-and-handoffs).
Keep that alternative as a reference. Track the per-lane regression
and the four-CPU mixed p99 across the capacity work. Revisit dispatch
fairness independently of the IPC API.

Shortening the claim or replacing the active list did improve some
outcomes. For instance checkindex raised E throughput at eight CPUs
by 5% while reducing p99 by 14% against checkmix. But on eight-CPU
F it raised p99 by 80% in the pooled data, losing all four pairs.
Checkshort also lost all four pairs there. A bitmap per destination
sized for every possible origin also couples endpoint memory to system
capacity. Keep these trials archived. Preserve the active list with
storage proportional to live requests.

### C2 deletion review

Remove the prediction and conditional writer acquisition. The
ordinary contiguous batch still publishes its tail once. A single
budget covers refusals and claim conflicts. Decode each offered
prefix once, keeping completion credit checks and accepted-entry
semantics common. Do not ship the role order policies, an array of
cached destinations, a second polling threshold, a CPU turn counter
or a special queue copy. Keep the idle poll, direct transfer and
general copy loop with their [isolated measurements](simplification.md).
The [next architectural change](../../plans/concurrency.md) must
replace the fixed process mask and packed reply scope.
