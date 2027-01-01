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
