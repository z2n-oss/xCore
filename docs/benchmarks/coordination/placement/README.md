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
