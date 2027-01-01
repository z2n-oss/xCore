# Independent task owners

The [last single-writer control](../capacity/README.md#separating-slot-order-from-image-layout)
is `3815470`. Keep slot reservation, publishing a runnable assignment
and its final retirement separate when attributing costs.

## Directory contention

[Host samples](slots.csv) report medians across workload shapes after
taking the median of five trials per shape. A pair reserves a slot and
returns it. The original index assumes an external exclusive writer.
It is safe only in the single-worker comparison. The ticket variant
protects each directory independently. The atomic variant claims a
vacant bit with compare and exchange. The first segment is direct.
Extended groups can change the nonempty list only under the directory
lock, when claiming the last bit or returning to an empty group.

With one worker the median rate fell from 53.0 to 47.4 million pairs/s
against the ticket. With eight workers it rose from 2.63 to 11.52.
The median sampled p99 grew from 3.41 to 4.19 µs at eight. Separating
the cell array from the bitmap and using a separate bit-claim path
each helped some cases. Neither held an advantage across workloads.
An extra active flag for 32-bit groups improved last-slot churn but
doubled the number of words and slowed the ordinary extended case.
Retry pauses also lost at four and eight workers.

The separate validation crossed 24- and 32-byte cells with three
populations and batch sizes on 3, 6 and 8 workers. The atomic word won
rate and sampled p99 in all 18 cases. At eight workers it delivered
12.27 vs 2.44 million pairs/s, with a 2.35 vs 3.64 µs p99. The slowest
worker took 1.65 times as long as the fastest, compared with 1.00 for
the ticket. This design trades FIFO allocation order for throughput.
It provides no per-worker fairness guarantee. Check guest progress and
tails after removing the outer writer. The directory never borrows a
task payload or protects an IPC transaction.

## Removing the common writer

The first ten studies in [trials.csv](trials.csv) and
[profiles.csv](profiles.csv) cover 1,110 KVM boots, including independent
diagnostic boots. Use the [kernel and patch hashes](images.csv) to
distinguish the prototypes. All used the same guest programs. Timings
are medians across nine measured iterations per boot after warmup.
Each latency is the median of the run percentiles, in guest TSC ticks.
The host has six physical cores with two logical CPUs per core. The
usual pin order is `0 2 4 6 8 10 1 3`. Each pair reverses launch order.
The diagnostic kernel counts boot and setup too. Writer wait time ends
when a ticket reaches the front. Reader drain time is part of the hold.

| Study | What changed |
| --- | --- |
| screen | `before` is P0.6. `leaves` adds independent device, registry, wake and CPU control ownership. `owners` replaces the common writer with a ticket and reader count in each gate. |
| striped | `rotation` queues on a conflicting gate. `lanes` separates the running callers' reader counters by CPU within each process. |
| single | `direct` claims the endpoint with the process ticket itself. |
| endpoints | `claim` separates endpoint ownership from writer intent. `line` isolates each stable cell on a cache line. |
| direction | `server` and `ordered` restore server-first acquisition over `claim` and `line`. A local reader protects the sender during port lookup. |
| diagnostic | `reserve2` reserves the gate set before draining any readers. Discovery rechecks links once after dropping the caller. |
| physical, smt, uneven | `bounded` processes at most the backlog at the start of a CPU control pass. |
| fifo | `fifo` joins the busy writer queue to prevent starvation. A second conflict takes tickets in increasing address order. |

In the striped comparison at eight CPUs, the shared reader word drove
sibling handle time from 2.45M to 11.79M ticks and word-wake p99 from
1,249 to 4,735. Spreading the counters reduced these to 2.53M and 1,630.
A 512-byte block in each live process separates the counters by a cache
line. Multiple CPUs can enter the same stripe. The writer checks only
the counters of the selected process. This removes the CPU-count scan
and shifts a bounded amount of work to writers.

Direct ticket acquisition also excludes independent local operations.
Two endpoints claimed in opposite order can both fail. The two-CPU
contention profile recorded 14,107 process acquisitions and 12,808 failed
process claims with caller-first `line`. With server-first `reserve2` it
recorded 953 and zero. These counts include different amounts of
work in the fallback. A separate endpoint claim allows handle and word
operations to overlap IPC. The cache-line boundary costs permanent
directory capacity. The ordinary process directory fits 32 gates per
page and the diagnostic build fits 16. Both grow on demand.

The eight-CPU lifetime profile dropped from 31,736 queued acquisitions
in `leaves` to 16 in `reserve2`. The two-boot `fifo` comparison against
P0.6 raised the eight-CPU rate from 241,805 to 615,824 lifetimes per
billion ticks. The typical p99 fell from 40,733 to 13,760. At four CPUs
interference still lost both pairs and at two CPUs cross-channel RPC
lost both. These are intermediate controls. The historical bests of
697,228 lifetimes at eight CPUs and 3.39M cross-channel RPCs at two
remain in the [ledger](../../baselines.md).

### Progress under unequal placement

Use four pairs with six vCPUs, changing only the host pin list. The
minimum counts completed joins by the slowest worker when the first
worker finishes 256. The last column measures the slowest worker's own
elapsed interval. Both values are medians.

| Host CPUs | P0.6 minimum | Bounded minimum | Slowest interval, P0.6 → bounded |
| --- | ---: | ---: | ---: |
| 0 2 4 6 8 10 | 253 | 242.5 | 5,968,825 → 2,340,562 |
| 0 1 2 3 4 5 | 255 | 247 | 5,779,627 → 3,213,514 |
| 0 2 4 6 1 3 | 246 | 178 | 5,961,189 → 3,205,410 |

With equal placement the slowest lane is close to the first. Mixing
shared and unshared cores makes the gap much larger even when holding
the vCPU count constant. A common queue tends to keep all workers in
step by delaying the faster workers. Removing it improves absolute
completion even for the slowest lane. The allocator does not guarantee
FIFO order. These observations do not guarantee fairness at saturation.

### Reducing work per call

Each row of [trials.csv](trials.csv) identifies its control series.
Compare variants within one series. The unchanged `split` kernel is
`57d4ee1`. Different boots of that same kernel can land in different
timing modes. In particular the two-CPU cross-channel median moved
from 2.70M in `reduction` to 2.38M in `calls`. Both used the same bytes
and pinned host CPUs. A difference between those two studies cannot
establish a code change.

| Series | Independent changes |
| --- | --- |
| reduction | `pin` scopes a memory handle operation to one reader lane and reuses the CPU index. `early` releases blocked caller claims before selecting the next assignment. `lookup` changes lane promotion and port revalidation. |
| calls | `refs` passes the initial owners by reference. `here` inlines the GS read. `extend` attempts to claim peers during discovery without dropping the caller. |
| paths | `compact` combines `pin` and `refs`. `isolated` additionally aligns the reader array in the metadata slab. `attach` instead adds the discovery extension to `compact`. |
| policy | `apart` gives the endpoint claim another cache line. `once` sends the first conflict to ordered control. `intent` checks for writer intent before publishing a new reader. |
| select | `guarded` combines `intent`, `pin` and `refs` and reads the sender's pinned CPU from the assignment. `promote` also transfers from a reader lane directly into a route claim. |

Memory close admits one owner. The x86-64 stack reservation in
`Process::try_close_memory` fell from 192 to 24 bytes with `pin`. It
removed one of two calls to `arch::cpu` and the full batch constructor.
Sibling handle time dropped 1.6 / 0.9 / 3.1% in `reduction`. All three
alternatives in that series also slowed Echo plus tmpfs in both orders
at every CPU count. Keep service costs visible in the combined test.

An initial discovery extension retained an unrelated process after
a listener changed. The replacement test rejected it. The measured
`extend` version restricts this optimization to the first scan.
It took 401 / 418 / 400 process tickets during the mixed-service
profile, down from 473 / 494 / 485. These are whole boot counts.
The elapsed changes were +1.4 / +0.4 / −0.7%. The extra acquisition
rule has no clear end-to-end benefit. Keep one reservation protocol.

Moving the route to another cache line halves the number of gates per
directory page again. At two CPUs it increased contention p99 by 80%.
Immediate ordered fallback failed the retry contract as expected and
lost 36.5% of four-CPU fan-in throughput in both orders. Keep bounded
retries. These results do not establish an optimal iteration count.

### Making writer progress explicit

When a writer reached the front of the FIFO, rejected arrivals could
still touch the reader count or claim and immediately undo the change.
The writer could observe a succession of these transient readers while
no operation had permission to enter. In the [host experiment](refusals.csv)
the gate starts closed. Every reader must fail. The writer checks for
drain 50,000 times. Each column is the median of five trials. With
11 readers the writer saw 38,905 false busy results on lanes and 37,984
on the endpoint. The longest median uninterrupted streak on lanes was
4,335 checks.

Check writer intent before publishing, then check again after publication.
The first check stops late arrivals from repeatedly writing to a closed
gate. The second protects a reader racing the initial ticket. The same
host experiment observed zero false busy checks with 1, 5 and 11 readers.
An operation already in progress can still delay a writer. This is a
progress property of the protocol, independent of the IPC rate.

### Missing overlap

One eight-CPU `apart` warmup failed in `policy`. Keep that run outside
the timing export. Its original output did not identify the assertion.
A separate diagnostic guest on the byte-identical kernel rejected two of
36 boots because one lane had made no progress at the first finish.
All lanes completed their full work. A second diagnostic recorded
whether the first worker had already finished at lane entry. Seventy-two
ordinary boots passed. Competing for one pinned host CPU reproduced
three failures in six boots. All three started the delayed lane after
another lane finished. Its first join took 14,386, 12,416 and 13,592
ticks respectively. This establishes one cause of zero overlap. The
original failure remains unattributed. Keep rejecting missing overlap
and report CPU, late start, first join and full lane time on failure.

### Releasing the outgoing assignment

From `handoff` onward, all timing controls carry the same diagnostic
guest package (`e0383340`). `p0`, `cut` and `basis` use the kernels of
`before`, `split` and `guarded` respectively. Never mix the two guest
packages in a pair. The two series cover 390 KVM boots.

Under the endpoint claims, an IPC wait saves the frame, commits the
wait, clears the CPU's pointer and transfers any ready peer. At that
point both the old thread and the peer may be used elsewhere. Return
only the action and assignment accounting to the CPU. Leave the claims
by scope exit before selecting the next thread and entering another VM.
The pending change check at dispatch is still required.

In `handoff`, an explicit release in the IPC path (`post`) and passing
ownership into dispatch for three waits (`detach`) increased four-CPU
contention IPC p99 by 74% and 97% against `p0`. Both increased Echo
plus tmpfs elapsed time in every pair. In `bounds`, the scoped return
(`scope`) changed that p99 by −4.7% and mixed service time by
+0.2 / −0.2 / +1.8% at 2 / 4 / 8 CPUs. Cross-channel rate changed by
−1.9 / −0.1 / +1.1%. Timing modes vary across boots. Keep the scoped
return because its type also prevents a borrowed pointer crossing the
boundary.

Using reader lanes for a remote word wake (`wordpins`, also tested in
`scopedpins`) saves a conflicting endpoint claim in some cases. It
requires another lifetime path and did not give a consistent benefit
for relay latency. Keep the existing pair protocol. Check the two-CPU
relay time and the four-CPU grant rate again in the final series.

## Space left after a peak

One cache-aligned process gate takes 64 bytes in the release build.
The original vacancy word indexed a power-of-two prefix. With a header
in the same page, 32 gates fit that rule and 31 more fit the page. The
diagnostic build had the same problem at 16 and 31 entries. There is
no need for a power-of-two count of cells inside a segment. The radix
tree indexes whole segments and the claim operation indexes one word.

Repeat the [host growth procedure](../capacity/README.md#after-a-peak)
on host CPU 10, with eight rotations per row. [Growth results](growth.csv)
use the median of run means and the median of run p99s for batches,
both in ns per operation. Exclude payloads and live reader lanes when
counting retained directory pages. A directory always includes the
stable ID, binding and exclusion state.

| Layout | Pages at peak 65,664 | Lookup after shrinking to 24 | Resolve live ID | Replace |
| --- | ---: | ---: | ---: | ---: |
| `scope`, 32 cells | 2,058 | 1.062 | 1.305 | 95.847 |
| `packed`, 63 cells | 1,047 | 1.391 | 1.766 | 94.094 |
| `prefix`, explicit first segment branch | 1,047 | 0.938 | 1.789 | 93.516 |
| `stride`, skip unbacked IDs | 1,047 | 1.031 | 2.039 | 93.731 |

The first-segment branch and unused names both helped raw lookup.
Neither shortened the full payload check. Keep dense indexing and a
single lookup rule. The cost of constant-divisor arithmetic is visible
in this microbenchmark. It saves 1,011 permanent pages at this peak.
The thread layout is unchanged. Growth still needs one directory
lock. Recycling a direct slot touches only its own vacancy word.

### Guest check

The `density` series tested all four layouts against `p0` over 255
boots. At four and eight CPUs, lifetime rate for `packed` rose 40.6%
and 136.1%. At two it fell 0.7%. Shared-service latency needs a
separate check. In the 216-boot `confirm` series at four CPUs, pooled
IPC p99 rose from 39,040 to about 143,000 ticks while total contention
time fell 0.6%. The 32-cell version also lost p99 in all four pairs.
Echo plus tmpfs elapsed time for `packed` rose 1.2 / 3.4 / 3.8%.
Neither the echo nor the file operation looks up a PID in its hot loop.
Both carry a handle, follow a published gate and look up the replying
thread. Division in the process directory cannot explain the timing
difference on those paths.

### Checking address placement

The `placement` series moves only the process translation unit's text
to the end of the kernel in `tailplain` and `tailpack`. It also boots
both normal controls. The [machine code hashes](placement.csv) cover
the final ELF text at each entry and length. With the normal link the
directory change moved eight scheduling, IPC and word functions by
64 bytes. With the alternate link the same eight functions have
identical addresses and bytes. Process reclamation still differs.

In 192 boots, normal packing raised service time by 2.6 / 2.0 / 2.5%
against `scope`. With matched addresses the changes were −1.1 / +0.1 /
+0.4%. Four-CPU cross-channel rate changed from a 10.1% loss to a 0.5%
loss. Four-CPU relay time still rose 16.7% in the second comparison
and the competing IPC tail varied in both directions. The data show
sensitivity to layout. They do not identify a cache set or explain
every timing mode. Keep the normal linker script.

## Which thread waits?

A good pooled percentile can hide the longest pauses. The diagnostic
package `649ca107` retains each client's batch samples until all threads
have joined. Before sorting the complete array it records the maximum
and percentiles within each client. In the service test it takes a
timestamp on the client CPU before the first batch and after the last.
Printing and sorting occur outside the measured loops. The first
diagnostic used the same labels as the normal service totals. The
driver rejected it. No observation from that build is in the tables.

[Client intervals](lanes.csv) give medians over nine runs per boot.
`lane_max` is the slowest single request batch in a run. `lane_p99`
is the largest of the client p99s. The two client totals are the
smallest and largest sum of batch times, with their ratio in `skew`.
Switch and IPC counts are the median differences between the last two
statistics calls over the nine runs. They include reporting overhead.
Compare only within a series. The unchanged timing drivers accepted
96 boots each in `timing` and `signal`.

In `timing`, four-CPU `p0` recorded a typical pooled p99 of 46,507
ticks but a maximum of 2.42M. `packed` had a higher pooled p99 of
73,774 and a lower maximum of 1.96M. At eight CPUs both exceeded
6.7M for a single batch. Once a continuously busy service wakes a
local client it can still consume more requests from elsewhere. That
client may wait almost the entire interval, then finish a series of
short batches. In an eight-CPU run, one long pause among 1,024
samples barely affects the pooled p99.

In `signal`, `reverse` drops the promoted caller's endpoint before
the destination. A competing sender sees the destination as available
only after the caller is free. Four-CPU worst client p99 changed from
404,557 to 409,988. Reordering those releases does not solve the delay.

The `turn` diagnostic rotates on a local wake during direct IPC if
the original caller remains runnable. It holds no endpoint claims
at rotation. Four-CPU maximum fell from 1,580,197 to 60,457, worst
client p99 fell to 45,408 and skew fell from 1.21 to 1.01. Switches
rose from 6,114 to 6,418. At eight CPUs maximum fell from 6,232,913
to 88,143, with 11,401 switches against 11,224. These results motivate
a scheduling experiment. A decision embedded in a single IPC path
would leave different wake rules for equivalent submissions.

### Trigger and dispatch

`arrival` has 378 accepted boots. One additional eight-CPU `packed`
lifetime run lacked overlap. CPU 5 first ran after the fastest finish.
Its first join took 14,194 ticks and its own interval was 2,295,194.
Keep the rejection and replace the entire boot. The retry used the same
image, driver and placement. In the separate lock profiles reversing
claim release changed failed route attempts in shared contention from
9,790 / 19,700 / 10,769 to 8,557 / 22,907 / 7,502. It does not remove
the conflict. There were no such failures for Echo plus tmpfs.

`ipcturn` moves the experiment to the common IPC return. `arrivals`
applies it to all syscalls. A local increase in ready work and a return
to the original trap frame together authorize one FIFO rotation. A
blocked or switched caller cannot trigger another turn. There is no
per-task credit, service classifier, elapsed-time threshold or extra
notification. Posted work that the owner has not admitted can still
wait for an interrupt or another trap.

The 375-boot `rootturn` series isolates the existing direct root
transition. `shared` uses it for ordinary FIFO rotation as well as
blocking handoff. `unified` also uses the syscall decision. The switch
attempts the destination VM only after selecting its pinned thread.
Failure leaves the old root before a blocking acquire. This uses one
routine for same-root, direct and deferred restoration. It does not
put IPC admission into the scheduler.

### Small calls

The [two-CPU syscall comparison](calls.csv) has four alternating boots
per image, each with a warmup and nine measured runs. Each run times
1,024 individual calls and a separate 4,096-call loop. Report the
median of percentiles and of mean loop cost in guest ticks. Use the
original guest from `before` through `guarded` and the revised one
from `p0` through `unified`. The driver applies the system test's
normal return and measurement checks.

Against `packed`, the unified return decision costs two median ticks
on self and poll. Empty enter stays at 190. Empty wake already rose
from 304 at `before` to 316 at `leaves` and 344 at `split`. Both
`shared` and `unified` measured 340. Word buckets now support more
than one blocking writer, and readers update the process stripe on
entry and release. The series bounds where the cost appeared. It does
not give a cycle attribution to individual instructions. Preserve
the [wait study](../../../plans/placement-and-waits.md) as the next
place to test work avoided when no address is registered.

### Decision before independent validation

The 96 `verifyturn` boots compare `p0`, `packed`, `arrivals` and
`unified` on the same diagnostic guest. At four CPUs the maximum batch
duration in a typical run fell from 2.56M to 45,246 ticks against
`p0`. At eight CPUs it fell from 6.85M to 89,406. Skew fell from
1.24 to 1.01 and from 1.11 to 1.01 respectively. Eight-CPU pooled
p99 rose from 67,674 to 75,819. Two-CPU pooled p99 rose from 14,887
to 25,574. A new ready client is no longer left until a service
voluntarily blocks, but switching earlier can interrupt useful work.

Compared with `arrivals`, the direct switch in `unified` reduced the
slowest client interval at eight CPUs from 8.95M to 8.18M ticks.
With two it fell from 1.98M to 1.69M. Four-CPU intervals were within
one percent. Select the common syscall decision and direct transition.
It needs no flag or control-specific scheduling branch. The decision
is local to observed queue growth and does not guarantee a global
fairness bound. Preserve the cost of more frequent turns on short
requests in the ordinary comparison.

The 25 screening and diagnostic series in [trials.csv](trials.csv)
and [profiles.csv](profiles.csv) cover 4,236 accepted boots in total.
The separate syscall checks used 36 more. Freeze `unified` at release
kernel `34e1ff571055`, diagnostic kernel `e2847be7d8b5` and guest
`e0383340efb2`. Preserve the previous and historical controls before
running the independently specified input.

## Independent progress

The `delay` captures add the same guest and a single-use control call
in two private builds. CPU zero holds a writer until receiving a signal
or until 2³¹ TSC ticks expire. CPU one waits until the writer is held.
In the lifetime workload a different process creates a child thread,
joins it, verifies the old ID and checks that all four mappings have
gone before it signals. In a separate run an independent IPC client
signals at the end of its first batch. Neither probe was compiled into
any timing image.

| Control held | Child lifetime on 2 / 4 / 8 CPUs | IPC batch on 2 / 4 / 8 CPUs |
| --- | --- | --- |
| P0.6 scheduler ticket | expired / expired / expired | completed on all |
| C3 process writer | completed on all | completed on all |

IPC could already proceed under the previous control gate when the
caller and destination were outside its closed set. The change removes
the extra shared writer from unrelated lifetime operations. At eight
CPUs the first C3 lifetime injection recorded completion under the
gate but failed a later workload check. That guest gives no more
specific reason. Preserve the failed boot and the unchanged repeat,
which completed the whole workload. These probes test independence,
not the cost of a typical switch or a bound on host scheduling.

## Frozen validation inputs

The common release guest is `e0383340efb2`. The old control and first
per-process build use the same overlap diagnostics from `21f3bde`.
The manifest for `p0`, `cut` and `chosen` was frozen before opening the
separate sibling design. Its first 2,863 bytes match the recorded
SHA-256 `6c03e3333f46cb68f9026f1e6b28fd1f263a8ac1fed8220c970fdd2f969211cb`.

### Ordinary comparison

The [selected input](selected/) contains nine samples per timing boot,
four alternating boot orders and three kernels. The 504 timing boots
and 45 profile boots passed. The table uses medians across the 36
samples per image and CPU count. A lifetime ends after its matching
join. Progress counts the smallest number of joins completed by any
worker by the first finish.

| CPUs | Lifetimes per billion ticks, P0.6 → C3 | Lifetime p99 | Progress out of 256 | Echo plus tmpfs time change |
| ---: | ---: | ---: | ---: | ---: |
| 2 | 217,738 → 222,502 | 9,645 → 9,065 | 255 → 253 | −0.9% |
| 4 | 299,109 → 440,758 | 17,331 → 9,215 | 255 → 246 | +0.5% |
| 8 | 239,352 → 638,982 | 41,134 → 13,159 | 252 → 180 | +0.7% |

All twelve lifetime pairs gained throughput. At eight CPUs the lock
profile recorded 31,742 queued calls on 32,141 scheduler acquisitions.
Process control queued 15 times in 32,486 acquisitions. Total writer
wait fell from 230,761,472 to 51,826 ticks. The old ticket paced workers
together. Once independent, the slowest worker can lag the fastest
on two shared host cores. The eight-CPU interval including that last
worker fell by 63%. The experimental fixed-slot `Reclaim-freshlife`
still leads on throughput by 8–13% depending on topology. Its storage
rules are superseded. See the [earlier lifetime analysis](../lifetime.md).

The [mixed IPC](selected/contend.csv) elapsed penalties are 3.3%,
5.3% and 5.2%. At two CPUs its pooled IPC p99 rose by 69.5%. At
eight CPUs wake p99 rose by 44.4%. Retain the earlier maximum and
skew measurements alongside this cost of a fairer local turn.
[Grants](selected/channels.csv) lost 10.4% at two CPUs and 1.6% at
eight across all four pairs. Both involve shared endpoint or handle
state. Keep the earlier [claim-order experiments](#making-writer-progress-explicit)
and the throughput deficit against historical controls in the endpoint
review. Echo plus tmpfs still takes 3.7–5.8% longer than the best
individual historical trials. The small difference between C3 and
P0.6 is comparable to the [link placement effect](#checking-address-placement).

The [migration control](selected/transfer.csv) at four CPUs rose from
3,350,837 to 4,337,917 ticks in all four pairs. Its median round trip
rose to 17,298. This workload changes affinity in a single address space.
A process writer still serializes every move. Revisit the [local migration
experiment](../lifetime.md#after-publishing-a-migration) on the selected
code with a separate control for the empty CPU continuation.

### Concurrent siblings in one address space

The [sibling workload](siblings/threadmix.csv) is separate from both
the handle benchmark and the disjoint lifetime test. Each creator runs
four warmup pairs and 128 measured sibling pairs. Both siblings publish
stack, TLS and ring identities before either can exit. They alternate
placement and join order and make 128 migrations per lane. Validate
complete work, early progress, stale IDs, missing retired mappings,
TLS contents, live objects and warmed page counts. Each interval runs
from start to matching join, so pairs overlap. Fairness is the fastest
lane's elapsed time divided by the slowest.

The adapter uses 64-bit thread identities, compares the signed 32-bit
exit value separately and bounds only the private test's sample buffer
at the largest input. The common parsers require exact token boundaries.
An initial parser with leading spaces in its field names failed to
read the first warmup. A new-format lock reader also rejected the
P0.6 binary report. Keep both attempts. The matching P0.6 reader and
the same common workload validator passed. The ordinary and diagnostic
kernels match the frozen controls byte for byte.

| CPUs | Lifetimes per billion ticks, P0.6 → C3 | C3 minimum progress | Worst lane p99 | C3 fairness |
| ---: | ---: | ---: | ---: | ---: |
| 3 | 41,298 → 40,559 | 238 | 214,481 → 206,200 | 97.2% |
| 6 | 35,717 → 34,799 | 243 | 613,087 → 583,031 | 97.8% |
| 8 | 31,736 → 31,809 | 240 | 1,011,173 → 933,507 | 97.1% |

All 36 timing and nine diagnostic boots passed. Worst-lane p99 and
maximum improved in every pair. Throughput at three and six CPUs fell
1.8% and 2.6% in every pair. Creation and join still share process
and VM control. Use this as a regression case for self-migration.
It has now been revealed. Reserve a fresh input for the next choice.
