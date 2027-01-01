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
