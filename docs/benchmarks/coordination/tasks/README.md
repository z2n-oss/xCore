# User tasks and ring ownership

Use a [scoped task](../../../specs/runtime.md#asynchronous-scopes) for
a foreground job, a reconnect or a pair of independent client operations.
Keep the ring API for a caller which already has a complete batch. A task
adds a frame, resumption and a join. It earns that cost when it also owns
cancellation, retry or a real dependency.

## Cost of a request

[asyncbench](../../../../user/bench/ipc/asyncbench.cpp) uses identical
request buffers, endpoint choices, reply checks and timing boundaries.
Each lane runs 256 batches after warmup. One client uses a single Echo
request or a pair of Echo and directory requests. The larger cases use
a pinned thread per vCPU. Width four stays fixed. The mixed case cycles
through widths one to four out of phase across clients.

The table shows median completed RPCs per billion TSC ticks, rounded to
thousands. Each cell gives the results for 2, 4 and 8 CPUs. Links lead
to every iteration, including the number of client kernel entries and
the batch p50, p95 and p99 in TSC ticks. The driver measures only
the timed client's enters. The elapsed interval also includes setup
of each message, result validation and the slowest lane.

| Requests | Exclusive | Direct SQ/CQ | Tasks |
| --- | ---: | ---: | ---: |
| One | [316 / 338 / 303](delivered/async_call1.csv) | [329 / 341 / 337](delivered/async_ring1.csv) | [330 / 328 / 324](delivered/async_scope1.csv) |
| Two independent | [330 / 334 / 312](delivered/async_call2.csv) | [457 / 450 / 451](delivered/async_ring2.csv) | [435 / 437 / 433](delivered/async_scope2.csv) |
| Four per client | — | [762 / 779 / 750](delivered/async_ring4.csv) | [690 / 758 / 720](delivered/async_scope4.csv) |
| Variable per client | — | [605 / 604 / 467](delivered/async_ringmix.csv) | [592 / 534 / 534](delivered/async_scopemix.csv) |

The two-request task needs 256–257 client entries for 512 RPCs. It
beats two serialized calls by 31–39% in throughput and trails a direct
batch by 3–5%. The direct ring also has a lower p99 there. Fork, page
creation and worker creation stay outside the measured workload.

The [cancellation case](delivered/async_drain.csv) times 128 drains per
run starting at the decision to cancel with a delivered grant. This
includes releasing the unclaimed handle and consuming the terminal event.
Median run p99 is 1,476 / 1,808 / 1,498 ticks. Each stale reply must be
denied. Other checks exercise withdrawal before submission, a racing
reply, an actual deadline, migration with a live grant, fork refusal
and restoration of the warm resource counts.

## Why the executor polls between generations

The [build identities](builds.csv) and [comparison medians](comparisons.csv)
cover the following changes. Comparisons use pinned KVM, nine iterations
per timing boot and alternating order between builds. The host has six
cores with two hardware threads per core. The normal pin order starts
with 0, 2, 4, 6, 8, 10, 1, 3. Lock boots run separately.

- `direct` compared the three interfaces in one build. The original
  graph scanned all blocked operations and their ancestors on every
  resumption. Four-CPU width-four throughput fell 33% from direct
  posting. `queue` compared that implementation with `alarm`, which
  maintains one earliest wake and requests immediate inspection on
  cancellation. It raised four-CPU width-four throughput 20% and cut
  p99 by 26% across three pairs. The two-request test lost 2.8% on
  four CPUs and gained 2–3% on the other placements.
- `validation` introduced independent widths, migration and 3, 5 and
  7 CPUs. The same executor in `drain` submitted partial prefixes when
  one branch was ready and its sibling had more work. Median client
  entries rose by 15–22% over direct posting.
- `batch` let newly started children run until the slot budget ran out.
  That candidate, `round`, matched direct entry counts within 1%. It
  improved mixed p99 but lost 28% of seven-CPU fixed-width throughput
  in two pairs. `transfer` changed host placement to 2, 4, 6, 8, 10, 1, 3.
  Fixed-width outcomes varied, including large swings in the unchanged
  direct control. On six CPUs all three mixed pairs lost, with median
  throughput down 42% despite 17% fewer entries. Grouping more submissions
  changes when peers can start and when completions are polled. The tests
  cannot isolate hardware placement from the timing of service dispatch.
  Reject that extension and keep one turn per currently ready task.
- `delivered` keeps the earliest alarm and the original polling boundary.
  The mixed p99 penalty against direct batches reaches 53% at two CPUs
  and 31% at four. Keep direct posting in continuous batch loops and in
  single-owner servers. The executor supports individual requests and
  structured operations with explicit cancellation. No scheduling decision
  depends on the benchmark width or host placement.

## Memory, startup and service traffic

The thread-local binding occupies one pointer in programs using an
executor or the fork wrapper. The arena lives on the calling stack.
There are zero frame heap allocations. The driver measured one, three
and seven occupied slots for widths one, two and four, including the
binary joins. Clang's `-Rpass=coro-split` reported 152, 216 and 384
bytes for the shell frame types. Up to four 768-byte slots cover the
controller, job, watch and a readiness or interrupt command. The probe
uses three 1,024-byte slots. Its frame sizes are 104, 384 and 448 bytes.

[Startup measurements](startup.csv) include the initial rollout and a
second comparison after deduplicating the client notification handler.
In the first probe build Clang lowered part of the event to a vector of
128 single bits. Sharing the named handler removed the unpacking and
cut the linked text from 21,729 to 8,497 bytes. The sequential probe
was 4,097 bytes. Shell text rose from 44,599 to 48,791 bytes. The first
12 boots changed prompt time by less than 1%. In eight follow-up boots
the two-CPU prompt rose 2% and the eight-CPU prompt fell 0.1%. Median
dynamic command time rose 4.6% and 0.7% in that follow-up. Each series
checks process identities, the boot job and live resource counts.

The [channel control](service/channels.csv) stayed within 2% in
throughput. The [mixed service test](service/streams.csv) changed by
+0.4%, −1.1% and +0.2% in elapsed time against the C7 builds. Its
remaining gap to earlier bests is 9.0%, 7.2% and 6.3%. The
[eight-CPU workers](service/workers.csv) lost 3% in aggregate,
with both initial pairs slower. A [three-pair repeat](recheck/workers.csv) after the
client change gained 4.4% in the pooled median with two paired losses.
The worker loop uses direct rings. The kernel and its measured algorithm
were unchanged. Retain the uncertainty and the [eight-CPU service
repeat](recheck/streams.csv) for the combined review. The C8 rollout
does not settle the earlier service deficit.

## Directory and console work

The service follow-up uses pinned KVM and [50 boot records](files.csv).
Run [startup.py](../../../../scripts/startup.py) with `--files`, a capture
directory per build, the pin order above and a new output directory.
The harness checks the complete listing against the adjacent archive,
a short text, the full license and the binary marker. The first group
warms the services. Medians and maxima cover twelve additional commands
of each kind per boot, including serial echo and the next prompt. The
submission delta includes both services, the shell and statistics traffic.
The same kernel runs throughout. Warm and final process, thread, region,
handle and outstanding-call counts match. The second stats sample reports
one fewer free page in every build, including the control. Use a repeated
warm cycle to check for growth.

- In `read`, two orders on 2, 4 and 8 CPUs compare `base` (f86c475),
  `listing` (three complete rows per file reply with grouped output)
  and `pipeline` (overlap the next read with the preceding print).
  Median submissions per twelve groups fall from 3,238 to 2,506.
  Two suspended packets and a join add 1,920 bytes of shell text.
  The 11,357-byte license already spends about 50 ms in console output.
  Overlap costs another 0.4–0.8% by CPU count. Remove that variant.
- The 46-entry boot listing costs 0.7–1.5% more wall time with grouped
  replies. Printing larger chunks changes the sequence of UART FIFO
  probes, waits and interrupts. In `fifo` we tested that boundary by
  sending each available group with one REP OUTSB, both alone (`fifo`)
  and with grouping (`groups`). The four- and eight-CPU license medians
  rise from about 50 to 64 ms. There are also slower boots for the
  unchanged control. Retain ordinary port writes. This rules out the
  proposed correction on this host and leaves the precise host timing
  effect unresolved.
- `ram` adds seventeen short directory names on 3 and 7 CPUs, with
  all entries checked in slot order. Median submissions fall from 3,694
  to 2,691. The three-CPU directory median improves 6.6%. At seven the
  control's entire console is slower, so the 30% directory improvement
  is an upper bound on these runs. Keep grouping for fewer directory
  resolutions, calls and console requests. Accept the small residual on
  long boot listings. Shell text grows 144 bytes and tmpfs text shrinks
  by the same amount. The file service still has a single commit owner.
