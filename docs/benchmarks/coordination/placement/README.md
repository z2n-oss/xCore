# CPU placement

## What the scheduler actually reads

[Placement counters](probe.csv) cover 42 separate KVM boots of
`5960f83` with a private diagnostic patch. Each row includes boot,
setup, a warmup and nine complete invocations. Preserve the original
guest and driver. One CPU writes each cache-aligned record. Shutdown
samples all CPUs without stopping the others. A final transition can
straddle the sample. Never use these modified kernels to rank release
times.

| CPUs | Published assignments | Calls to choose | Singleton / local event exits | Park scans for placement | Found parked | Load scans | Examined loads / remote |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 189,101 | 52,676 | 47,728 / 4,373 | 575 | 256 | 319 | 612 / 297 |
| 4 | 255,876 | 80,087 | 74,645 / 4,726 | 716 | 643 | 73 | 200 / 142 |
| 8 | 409,913 | 133,358 | 127,111 / 5,130 | 1,117 | 1,090 | 27 | 75 / 53 |

At eight CPUs only 0.84% of choices used the idle scan. Of 27 load
scans, 24 exited after finding zero pressure. Three had to compare all
loads. A second scan repeats the eligible prefix previously read by
the same caller. At two CPUs 275 of 319 full load scans found no zero.
The absolute population is small in these particular programs.
A post to an existing IPC peer can use the last CPU directly. The
published count includes these decisions too.

| CPUs | Timer checks / rechecks | Eligible / tested parking flags | Remote reads | Early exits | Idle entries / exits | Wake words / destinations |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 538 / 3 | 1,698 / 1,635 | 582 | 63 | 11,657 / 11,643 | 11,422 / 11,422 |
| 4 | 1,063 / 0 | 3,927 / 2,725 | 1,190 | 578 | 23,779 / 23,737 | 23,237 / 23,472 |
| 8 | 1,975 / 0 | 10,911 / 4,815 | 2,256 | 1,076 | 27,885 / 27,787 | 25,738 / 27,490 |

This table includes timer donation checks as well as ordinary choices.
An early return skips at least one eligible CPU. A remote read names
another CPU, regardless of where the cache line resides. The diagnostic
counts idle transitions when returning idle and dispatching again.
A per-owner advisory mask would need an update at each transition.
The single-node test host has six cores with two hardware threads each.
It cannot measure cross-node traffic. The summed `cycles` column includes
serializing timestamp instructions, counting eligible bits and updating
the counters. Use it only to locate frequent activity.

The migration workload alone contributed 82,491 of the 133,358
eight-CPU decisions. Of those, 82,091 recognized a singleton. Investigate
ownership on this path before changing the idle hint. Check a denser
choice workload separately. The [previous parking experiment](../README.md#idle-notifications-and-cpu-ownership)
used a shared word for wake correctness. An advisory hint is a different
candidate. Preserve the local handshake in every case.

## Cache-line controls

Run `xmake build placement-bench` in release mode. Use
`build/release/placement-bench 0 2 1` and reverse the two peers for
the second run. Check the host topology first. Here CPU 1 shares the
reader's physical core and CPU 2 is on a different core.

The [host controls](host.csv) use 32,768 timed reads per case. In both
cases the peer writes a value and publishes readiness on a separate
line, then waits for acknowledgment. The reader times a local line or
the just-written line between serialized TSC samples. For separate cores
the local median was 44 and 38 ticks. The transferred line took 156
and 128. On sibling threads the corresponding ranges were 40–46 and
40–42. The timings include both timestamp fences.

A different test times 101 batches of 4,096 concurrent updates per
worker. Report elapsed ticks per set-and-clear pair including final
synchronization, with the workers running in parallel. Separate lines
took 29 and 28 on distinct cores. Adjacent independent flags took 123
and 96. Distinct bits in one word took 128 and 100. The last two
results are close. Sharing a writable line matters even if the logical
flags are independent. This does not estimate the cost of a rarely
changed bit or a read-only set intersection.

## Removing process-wide serialization from self-migration

[Transfer timings](migration/transfer.csv) hold the guest constant and
use two pinned release boots per cell, one warmup and nine measurements
per boot. The 180 accepted boots cover seven workloads and separate
migration profiles. One extra eight-CPU `move` boot without lifetime
overlap was rejected. CPU 3 started late and its first join took 14,354
ticks. The full repeat passed. The control guest checks its affinity,
identity, TLS marker and CPU on every leg. Both timestamps belong to
the starting CPU.

| CPUs | P0.6 | Frozen C3 | Local handoff and park | Local handoff and existing poll | Selected p99 |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 1,661,139 | 1,735,980 | 2,825,781 | 1,576,209 | 7,004 |
| 4 | 3,618,029 | 4,345,248 | 4,252,032 | 1,574,221 | 7,727 |
| 8 | 6,892,090 | 6,312,124 | 4,616,835 | 1,670,606 | 8,000 |

[Writer counts](writers.csv) include setup and shutdown. The eight-CPU
migration profile went from 24,551 queued writer calls and 161.6M
ticks of wait to zero queued calls. Both local variants remove that
queue. The immediate park often leaves a CPU just as its successor
publishes the next assignment. Retaining the existing common poll
improves all three sizes. No additional spin budget or migration hint
is needed. The fixed-slot `Policy-movepost` results are still 16–25%
lower in elapsed ticks relative to those historical times. The earlier
guest had a scalar CPU mask and a different CPU check. Treat these as
historical context only.

[Concurrent siblings](siblings/threadmix.csv) used 27 further boots.
Compared with the frozen control the selected throughput rose 1.0%,
0.5% and 0.4% at three, six and eight CPUs. The worst lane p99 changed
by +4.0%, +1.2% and −2.4%. A sibling's creation and collection still
require exclusive control. A local reassignment cannot remove that
cost or promise faster completion on every lane.

### Checking the IPC cost

The [additional series](matched.csv) uses the original guest. The 100
`mixcheck` boots include profiles and the 64 `isolate` boots use the
release configuration with a diagnostic switch. In the latter, the
two kernel ELFs differ at one data byte, file offset 167,944. Only the
affinity setter reads the switch, before attempting the local change.
The instruction addresses and contents match. The switch is absent
from production.

With the normal link, two-CPU mixed IPC took 9.3% longer in three of
four boot pairs. With identical code layout it was 1.4% faster by
the pooled median. The four-CPU cross-channel loss went from 11.4%
to 2.1%. Two-CPU cross-channel throughput was 3.0% lower in all four
matched pairs. Four-CPU grants were 5.2% lower in the matched run but
only two pairs lost. The new path affects initial pinning, with no
affinity updates in the timed message loop. The retest rules out a
uniform IPC penalty of the size seen in the first comparison. It
does not attribute smaller differences to a specific cache line.
Preserve the separate cross-channel and grant results in subsequent
comparisons. The migration gain survived a byte-matched code layout
at both sizes, with four-CPU elapsed time down 64.6%.

## Choosing among many CPUs

A separate guest forces a real choice. A worker leaves its home CPU
for any other eligible CPU, checks the returned mask, CPU and TLS,
then pins itself home again for the closing timestamp. Each worker
completes 256 round trips. The one-lane, half-full, full and double
occupancy cases use the complement of the home bit. The narrow case
rotates a pair of eligible CPUs. The [diagnostic counts](broad.csv)
come from ten extra boots of the original selection policy. With
eight CPUs at double occupancy, 40,856 of 40,986 choices that checked
parking then read loads. They visited 286,945 parking flags and
285,978 loads, 285,977 on remote CPUs. This is a real cost in broad
migrations. Ordinary IPC mostly avoids that search.

The [selection trials](placement.csv) cover 120 boots and 80 tie-order
controls. Each cell is the median of two boots with nine measured
invocations per boot after one warmup. Percentiles are per invocation
over all round trips, with the slowest lane's p99 also reported.
For fewer than 1,000 observations the empirical p99.9 is effectively
the maximum. `hot_ppm` counts the busiest destination's share per
million choices. Keep the old singleton test in `move`. The other
variants recognize a singleton across every word. The kernel uses
the integer trailing-zero builtin on a known nonzero value. Including
the installed standard library's bit header in a general-register-only
translation unit also instantiates unsupported floating-point code.

| Eight CPUs, elapsed relative to two scans (`single`) | One lane | Half | Full | Double | Narrow |
| --- | ---: | ---: | ---: | ---: | ---: |
| Publish idle bits only (`hints`) | +1.9% | +3.0% | +5.1% | −1.7% | −3.5% |
| Read the intersection too (`bitmap`) | +6.9% | +5.8% | −3.3% | −0.6% | −1.3% |
| Parking then any eligible peer in cyclic order (`locality`) | +0.3% | −6.2% | −36.2% | −18.0% | −6.5% |
| First zero pressure or lowest observed load (`pressure`) | −69.8% | −25.6% | −9.0% | −5.4% | −1.8% |

Only the owner changes its idle bit, on entering idle or dispatching
again. A remote post never writes this mask. Intersect each nonempty
affinity word with the hint and recheck parking for every candidate.
The owner can already have work while its bit is set. Misses fall
back to pressure for placement. Publication, the park flag and the
last drain still decide whether an IPI is owed. [Separate counters](advisory.csv)
from 16 boots show 5,564 stale positive bits over 10,266 lookups
at half occupancy with eight CPUs. Under ordinary eight-CPU contention
there were only 26 lookups and 18,663 transitions. The cost of writing
a compact shared word can dominate the saved reads. Keep the flat
affinity bitmap and skip the extra idle index.

Pressure includes posted assignments. A zero can select a CPU still
polling before it goes idle. This agrees with the earlier handoff
experiment, though these timings cannot identify the hardware sleep
state. Omitting pressure altogether helps at saturation but raises
partial-load p99 by 6.5% and 3.1% at four and eight CPUs. Rotating
the order of equal-pressure candidates (`cycle`) also helps distribute
a burst. It raised ordinary four-CPU cross-channel p99 by 47% and
lowered grant throughput by 11.2% in the two original pairs. Retain
one pressure pass with the first zero as a sufficient answer, and
use the existing parking test only for timer donation. Finding a
minimum still costs a full pass when all eligible CPUs are busy.

Keep [wake targets](../capacity/wakes.md) separate. On eight CPUs
the diagnostic issued 27,490 target notifications from 25,738 touched
words over 2,395,567 flushes. Most flushes never walk the mask. Each
CPU owns a padded row, 16 KiB total for 256 CPUs and 48 KiB for 384.
That quadratic cost has a real limit at high counts. Current hardware
routing and the measured delayed-issuer benefit do not justify another
allocator or a tree on this path.

### Independent and ordinary checks

Freeze `pressure` before using [staggered subsets](unseen/place_spread.csv).
There are C+1 workers, nonempty pseudo-random subsets and staggered
yields. In 36 boots at three, five and seven CPUs, elapsed time changed
by −0.2%, −3.6% and −11.3% versus `move`. Worst lane p99 changed by
+0.2%, −14.4% and −9.3%. Cyclic order was faster here too. Its extra
ordinary losses outweigh the gain on this one distribution.

The ordinary [channels](ordinary/channels.csv), [contention](ordinary/contend.csv),
[interference](ordinary/interference.csv), [lifetime](ordinary/lifegroup.csv),
[relays](ordinary/relays.csv), [streams](ordinary/streams.csv),
[remote creation](ordinary/thread_remote.csv) and [transfer](ordinary/transfer.csv)
tables combine the initial 216 boots with the matching release pairs
of a further 126. One additional eight-CPU `single` invocation failed
the overlap condition. CPU 5 started late with a first join of 20,292
ticks. Keep that refusal and the successful full repeat. The
[post-growth comparison](regrowth.csv) adds three waves of 137 processes
and 274 threads before timing. Lifetime throughput changed by −0.1%,
+1.1% and −0.5% against the same release on a fresh boot. Eight-CPU
stream time fell 0.6%. Two-CPU grants lost 8.5% in the pooled median
but in only one of the two boot pairs.

The release comparison against `move` shows four-CPU contention
taking 5.7% longer, four- and eight-CPU interference losing 7.9%
and 2.2% throughput, and eight-CPU stream time rising 1.4%. The
singleton-only variant already lost 9.6% in the initial four-CPU
contention trial, even though these masks fit one word. Check code
layout separately. In [80 further boots](causal.csv) two diagnostic
ELFs differ only in one data byte at file offset 167,944 enabling
the parking pass. Without it, four-CPU contention took 2.1% less
time, interference throughput changed by −3.0% and +0.6%, and stream
time fell 0.9% at eight CPUs. Four-CPU interference p99 changed by
less than 0.1% compared with +22.3% on the release links. These
differences do not support attributing the whole cost to the policy.

Eight-CPU grants remain a limitation. Throughput fell 0.2% and 0.7%
in all four pairs of each comparison, with p99 up 2.7% and 3.3%.
Choosing an already parked peer can be useful for that traffic.
Restoring the extra scan has large measured costs under light and
partial loading. Carry this small loss into the next comparison.
Avoid a workload-specific placement rule. The switch and advisory
state are absent from the production image.
