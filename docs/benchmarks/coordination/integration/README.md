# Integration and recovery

Run `XCORE_ACCEL=kvm xmake test system/mixed`. The harness adds one
[ordinary client](../../../../tests/qemu/mixed.cpp) to a temporary
archive. No test service, fault handling hook or extra counter is
needed in a distribution image.

## Progress with services down

Launch a spinning application and a background client from the real
shell. While the client works, replace the manager, require both PIDs
to survive, stop Echo and require the client to report its disconnection
through tmpfs. Start Echo, observe a fresh successful exchange, crash
tmpfs, read back the old file and change its contents again. Require
another acknowledgement before ending the test. A static command,
a faulting child and a dynamic program run in the same interval.
Repeat with the same live owners and no injected outages.

One round takes a private snapshot, edits its source and checks both
values. The client posts a read-only grant and a file read together.
It checks both tickets, the transferred value and refusal of writable
access in Echo. A lost receiver is allowed only across a restart.
The guest reports successful grants. `stats ipc_grants` counts only a
particular batch path and does not cover this pair of different ports.
The host checks preemption, COW copies and all six live resource counts.

[Three pinned runs](mixed.csv) on each of 2, 4 and 8 KVM CPUs used
prefixes of host CPUs 0, 2, 4, 6, 8, 10, 1, 3. In total 31,169 pairs
included 31,138 successful grants. Each measured duration includes the
snapshot and both responses, excluding progress reports and reconnect
sleep. Percentiles cover the most recent 4,096 rounds or the entire
interval if shorter. The host determines the interval by completing
real commands. Round counts cannot be compared as throughput.

| CPUs | Replacement p50 / p99 (µs) | Same owners p50 / p99 (µs) |
| ---: | ---: | ---: |
| 2 | 5.69 / 15.95 | 4.85 / 11.80 |
| 4 | 9.74 / 42.26 | 10.76 / 60.62 |
| 8 | 8.41 / 33.00 | 8.54 / 41.05 |

These are medians across boots. Two-CPU samples include pauses of
about 10 ms under CPU pressure. Shorter service outages do not bound
the maximum scheduling delay.

## Checking reclamation

The first replacement held an extra checkpoint handle. The mapping
already retains the storage. Consume the startup handle with RAII and
only keep a handle for the first deposit into init. Repeated runs then
returned to 29 handles and zero outstanding calls.

Repeatedly replacing services could also change the free-page count by
one in either direction. A temporary build counted live per-CPU slabs
for process reader slots. In [nine three-cycle runs](slabs.csv) the
free pages plus these nonempty slabs stayed constant after warm-up in
every run. Replacement can leave the same number of live objects on
different CPU owners. Empty slabs are returned. Removed the diagnostic
instrumentation. The permanent test checks object counts across the
failure itself and requires **exact** frame recovery when the same
services handle a second round of application work.

## Release comparison

The [diagnostics review](diagnostics.md) changed the layout and size
of both images. It also removed a per-character terminator write.
The [build identities](builds.csv) give SHA-256 prefixes. `before`
is `d5044a5`, `release` is the first candidate and `run` is the
selected build in `f661377`. The release volume is recorded under
`C9` and `C9Mixed` in the [ledger](../../history/stages.csv).
Keep partial results and earlier peaks in the comparison.

Use [compare.py](../../../../scripts/compare.py) on copies of the two
captures with `--tags a b --cpus 2 4 8 --pin 0 2 4 6 8 10 1 3`,
`--timings streams workers threadlife grants lifegroup` and
`--locks workers threadlife streams`. The second series reverses the
order. Each result below compares the pooled median of nine samples
per boot with the control in the same series. Diagnostic boots are
separate. Positive values improve rates and increase times.

The [first comparison](paired/) and [first mix](grid/holdout_f.csv)
used 84 KVM boots. The [selection](selection/) and
[independent mix](independent/holdout_e.csv) used 90. A further
112 boots isolated changes and checked repeatability. See the
[per-boot medians](isolation.csv) and [lock profiles](contention.csv).
The alternate placement used prefixes of 10, 8, 6, 4, 2, 0, 11, 9.

| Selected metric | 2 vCPUs | 4 vCPUs | 8 vCPUs |
| --- | ---: | ---: | ---: |
| [Echo with tmpfs](selection/streams.csv) elapsed | +1.1% | −1.6% | −1.2% |
| [Single thread lifetime](selection/threadlife.csv) p99 | −1.6% | −1.2% | −1.1% |
| [Concurrent lifetimes](selection/lifegroup.csv) rate | +1.1% | +3.9% | −0.1% |
| Same, least progress by a lane | +0.4% | +1.6% | −0.6% |
| [Shared receivers](selection/workers.csv) rate | +1.5% | −26.2% | +5.8% |
| Same, batch p99 | +10.5% | +7.2% | −8.9% |
| [Capability transfer](selection/channels.csv) rate | −7.3% | +0.9% | +0.3% |
| Same, batch p99 | +5.1% | −4.4% | −6.6% |

Reproduce the historical comparisons from a clean checkout with
`python3 scripts/baselines.py --stage C9 --paired before` and repeat
for `C9Mixed`. The earlier best may come from different images for
each cell. These comparisons include changes across several stages.

### Rechecks and remaining costs

**Time and service work.** Echo with tmpfs took 0.64/0.15/0.31% less
time than the last accepted result but 9.59/7.11/6.27% longer than the
best earlier runs. Two more pairs at two CPUs on each placement gave
−0.03% and +4.4%, each with one slower boot. Neither timer profile
queued a single acquisition on any topology. The
[clock experiment](../time/README.md#costs-and-deletion-review)
removed redundant reads and conversions. Absolute deadlines still
require a precise clock read on timed waits. Keep that cost for short
waits and idle interrupt savings. It explains part of the historical
gap. We have no evidence that another timer lock would help here.

**Thread lifetime.** The first two-CPU p99 rose 29.4%. Four more
orders with the candidate kernel alone, archive alone and both gave
−1.6%, +1.5% and −0.7%. Control boot medians ranged from 6,410 to
9,318 ticks. The selected p99 of 6,686/6,684/6,703 guest TSC ticks
improved on the previous best on all three topologies.

**Shared receivers.** The first eight-CPU rate fell 7.7% and a repeat
lost 4.0% across four orders. Another four orders held archive size
constant when restoring the original channel program (+2.7%). Keeping
static symbols with equivalent load segments gave −1.0%. The first
candidate now gave +0.7% and the selected build was level. At four
CPUs the large drop in the table shrank to 0.7% on repeat, with
p99 still up 20.5%. Rotating the pins gave −5.9% in rate and −2.7%
in p99. The selected rate trails the best by 17.2/33.1/0.2%.

The shared destination really does serialize work. At four CPUs the
process gates queued 211 of 3,144 acquisitions versus 239 of 3,272 in
the control. At eight CPUs these counts rose to 15,286 of 32,480 and
15,100 of 32,419. These samples identify contention at high fan-in.
They cannot attribute the four-CPU slowdown to a new lock dependency.

**Transfer remains an open performance risk.** On two CPUs, all six
paired boot medians across selection and the two placement checks lost
rate. The rechecks gave −1.4% and −2.3% with p99 level and +6.3%.
The three selected rates trail historical peaks by 19.5/16.6/9.1%.
Four more two-CPU orders isolated the kernel (−0.5%), the archive
(−1.3%) and both (−9.3%). The last result lost in every order. Both
images show rate clusters near 1.20 and 1.35 million requests per
billion guest TSC ticks. The handle profiles counted 57,490 or 57,491
acquisitions each with zero queued.

After normalizing addresses, twelve user submission, receive and driver
routines had identical instructions. Five kernel IPC routines differed
only in addresses including panic literals. Output runs after timing.
Layout and resident pages changed, but the precise cause of the two
timing modes remains unresolved. The single-terminator change reduced
resident space and output work. It did not reliably recover transfer
throughput. Keep the measurements and the simpler writer. Stop here
without adding alignment, poll or topology policies.

### Independent check

With a separate request mix on 4/6/8 vCPUs, rate changed by
−0.9/+4.1/+2.8%, p99 by +1.0/−5.4/−26.9% and fairness by
+0.7/+2.6/+3.9%. On eight CPUs the slowest lane's p99 improved by
18.4% against its pair and 25.5% against the prior accepted result.
Its 137,693 ticks are still far above the earlier best of 52,576.
Keep the slowest lane visible alongside aggregate throughput.

Each timed change leaves the IPC admission, reply and transfer rules
intact. The failure client, diagnostic kernel and comparison variants
remain outside the distribution images. The normal path has one owner
per reply, a separate client ticket and one grant transfer at delivery.
The shell owns foreground observation. Init holds the recovery records,
and the manager owns policy. No service call goes through a new proxy.
