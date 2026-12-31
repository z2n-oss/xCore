# User thread context on KVM

## Costs measured

Use [the shared comparison driver](../stabilization/README.md#comparing-two-builds)
with the following `--timings` selections. The programs verify their own
values and the driver compares resource counts after teardown.

| Workload | Shell command | Metric |
| --- | --- | --- |
| `base` | `sysbench base` | Pinned pairs of set-pointer calls with and without a hardware change. |
| `threadlife` | `sysbench threadlife` | 256 create/run/join cycles on one CPU. A second set of 256 measures when the parent first observes a worker in user code. |
| `thread_remote` | `sysbench thread_remote` | Same trial, with the parent on CPU 0 and workers on the last CPU. |
| `tls` | `tls` | 512 batches of 64 reads per operation on one CPU. Includes an empty call to compare with the out-of-line pointer probe. |
| `dispatch` | `dispatch` | Two competing workers pinned to each CPU. Every yield must switch. |
| `relays` | `relays` | Separate processes exchange tokens over aliases of shared memory. Every receive must actually block. |

Only the parent timestamps creation, first observation and join. The
worker announces itself after the CRT is ready and stays alive until
observed in the second series. `seen` includes a yield on the local
CPU or visibility delay on a remote CPU. The aggregate time and frame
and invalidation counters cover the first series alone. The counters
are machine-wide. Always check for drift after join.

## Writing a thread pointer

The original `set_tls` measurement passes an unchanged value, so the
kernel skips the hardware write. The [new pair](../../../user/bench/sched/thread_base.hpp)
sets a probe address and restores the original pointer. Both the
unchanged and the changed case check the actual FS:0 memory operands
at both points and both return values. Neither permits compiler TLS
access during the temporary change. Each distribution measures 1,024
pairs. A separate loop of 4,096 pairs amortizes the timestamp cost.

All three [hardware variants](hardware/base.csv) use the same boot
archive, driver and scheduling protocol, before changing placement.
`trialmsr` uses WRMSR with a software record of the current thread
pointer. Both direct variants enable [FSGSBASE](https://docs.kernel.org/arch/x86/x86_64/fsgs.html).
A live user thread can change both FS and GS. Preserve both on a
switch and clone both from the caller's hardware state on fork.
`kgsmode` uses the kernel GS base MSR to reach the user value saved
by [SWAPGS](https://intel.github.io/SDM/instruction/SWAPGS.html).
`swaymode` briefly swaps back around a single register instruction.
Those sequences have interrupts masked and contain no memory operand.

| 8 CPUs | Same p50 | Changed p50 / p99 | Increment per write | [Rotation p50 / p99](hardware/dispatch.csv) | [Local lifetime p50](hardware/threadlife.csv) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original MSR | 352 | 634 / 642 | 141 | 1,202 / 1,300 | 8,098 |
| Direct FS with GS MSR | 350 | 362 / 386 | 4 | 1,392 / 1,560 | 7,841 |
| Direct FS and GS | 352 | 362 / 386 | 4 | 1,034 / 1,118 | 7,511 |

The increment is the difference between the loop medians divided by
8,192 hardware changes, in guest TSC ticks. This estimates the extra
work of taking the changed-value branch on this KVM host. It is not a
bare instruction latency or a prediction for other hardware. The
[remote lifetime](hardware/thread_remote.csv) and [cross-CPU IPC](hardware/channels.csv)
gains are smaller. The [forced wait](hardware/relays.csv) exposes the
price of capturing both user-writable registers before publication.
Reject the extra GS MSR traffic. Evaluate the direct pair again with
independent parking flags.

For the direct test build the user program installs a different GS per
thread and temporarily changes FS across timer preemption, 16 migrations,
512 mandatory blocked waits and fork. It checks both hardware bases and
restores the real pointer before calling C++. Two eight-CPU KVM boots
used these extra checks. A separate two-CPU KVM boot used
`-cpu host,-fsgsbase` with the ordinary test program and confirmed that
the instruction path was disabled.

## Scope of live register reuse

The [combined comparison](ownerreturn/dispatch.csv) uses the new workloads
in one archive. It compares the original kernel (`msrbase`), owner counts
and separate parking flags (`parkfirst`), live return and uncontested
yield (`parkreturn`), then direct FS and GS (`archtry`). Each has two
paired boots on 2, 4 and 8 CPUs. The [mixed service workload](ownerreturn/streams.csv)
took 12.38, 12.88 and 12.75 million ticks with the direct instructions.
[Local thread lifetime](ownerreturn/threadlife.csv) improved by 5–7% and
[remote lifetime](ownerreturn/thread_remote.csv) by 2–3% compared with
the original kernel. Throughput on [independent pairs](ownerreturn/channels.csv)
and [pairs beside worker churn](ownerreturn/interference.csv) varied
considerably at four CPUs.

The two-CPU [mixed benchmark](ownerreturn/contend.csv) lost time in
its IPC phase even though the [forced relay](ownerreturn/relays.csv)
and uncontested yield improved. A [four-pair investigation](handoff/contend.csv)
confirmed the IPC regression on both two and four CPUs. The median
IPC phase grew by 14.6% and 14.2% with the direct pair (`earlygs`).
Moving the base save after FXSAVE (`lategs`) reduced the effect on
four CPUs but retained it on two. A kernel without FSGSBASE but with
the same poll shortcut (`pollsmsr`) also reproduced the loss. The
control was `origmsr`.

With reuse limited to address waits (`wordreuse`), IPC took 1.58 versus
1.64 million ticks at two CPUs and 3.98 versus 3.95 million at four.
The [eight-CPU cross rate](handoff/channels.csv) rose from 7.09 to
8.21 million. [Forced relay p99](handoff/relays.csv) fell from 21,057,
15,055 and 13,933 to 12,032, 9,486 and 10,897. Avoid an IPC shortcut
whose effect depends on the return timing of a shared server. The
experiments isolate the control path. They do not prove a specific
cache miss or hardware cause.

## Passing the identity by value

The [next 120 boots](returnid/contend.csv) replace the CPU field with
a live ID carried by the 16-byte return record. The ordinary IPC path
carries zero. `releasebase` is the initial kernel, `markerword` the
CPU marker with direct bases, `lateidle` the value design with MSRs
and `latedirect` its direct-base counterpart. All use the same archive.

| CPUs | Original / by value / direct [relay p99](returnid/relays.csv) | [Dispatch p99](returnid/dispatch.csv) | [Cross rate](returnid/channels.csv) in millions | [Echo and tmpfs](returnid/streams.csv) in million ticks |
| ---: | --- | --- | --- | --- |
| 2 | 19,817 / 10,446 / 16,649 | 1,058 / 1,065 / 922 | 2.14 / 2.67 / 2.71 | 12.78 / 12.91 / 12.30 |
| 4 | 15,668 / 9,405 / 9,676 | 1,060 / 1,093 / 922 | 3.88 / 3.68 / 3.81 | 13.06 / 13.08 / 12.74 |
| 8 | 12,504 / 12,476 / 11,074 | 1,304 / 1,307 / 1,131 | 7.55 / 8.15 / 8.26 | 13.36 / 13.47 / 12.83 |

Keep the ID in the return record. The MSR version isolates this change.
The direct version shortened the two-CPU mixed IPC interval from 1.71
to 1.58 million ticks. Four CPUs still show variable modes, including
a long p99 for mixed yields. Keep both paths as controls when changing
the admission protocol. No linked program is allowed to assume that
the host's CPU feature bits alone imply that the OS enabled the feature.

## Selected CPU policy

The next [144 boots](bases/base.csv) use the by-value ID throughout.
`t1base` is the original MSR kernel. `maskedbases` and `nativebases` use
the same volume and driver. The sole change in that pair is QEMU's
`-cpu host,-fsgsbase` versus `-cpu host`. To repeat the trial pass both
capture paths to `scripts/compare.py` and add
`--mask-fsgsbase "$d/maskedbases"` with the same path used for the
masked capture. This is also how to replay `msrref`, `msrpack`,
`msrret` and `msrwake` in the following experiments. Check the reported
`user_bases` value in the separate KVM SMP scenario. The flag means
that **every** online processor agreed on the mode before any user
thread could start. Each number below is a median of 18 observations
from two opposite-order boots. Times are in guest TSC ticks.

| CPUs | Unchanged pair p50, masked / enabled | Changed p50 | Changed p99 | [Dispatch p99](bases/dispatch.csv) | [Local lifetime p50](bases/threadlife.csv) | [Remote lifetime p99](bases/thread_remote.csv) |
| ---: | --- | --- | --- | --- | --- | --- |
| 2 | 344 / 350 | 626 / 362 | 652 / 384 | 1,076 / 926 | 8,303 / 7,785 | 29,387 / 29,068 |
| 4 | 344 / 352 | 626 / 362 | 651 / 382 | 1,073 / 934 | 8,306 / 7,828 | 31,550 / 28,759 |
| 8 | 344 / 352 | 624 / 362 | 651 / 382 | 1,316 / 1,128 | 8,045 / 7,544 | 32,683 / 29,599 |

At eight CPUs the changed and unchanged loops imply about 141 extra
ticks per write with the MSR fallback and 3 with direct access. The
two live hardware reads on a pair that sets the same value still have a
cost. [Echo and tmpfs](bases/streams.csv) used 2.7%, 6.3% and 3.6%
less time with direct access. The [independent IPC rate](bases/channels.csv)
moved by +2.2%, +3.6% and −1.4%. The [mixed IPC phase](bases/contend.csv)
varied in both directions. A [mandatory shared wake](bases/relays.csv)
took longer with direct bases on five of six boot pairs. That case
saves registers even when it can subsequently reuse them. Test its
ownership and cache layout separately.

## Who writes a sleeping thread's result

A shared wake reads the matching physical key and queue links. It removes
the waiter, disarms it, finds its eligible CPU and hands off an assignment.
In the original layout those fields span more than one line. With direct
bases the waiter also writes FS and GS near its matching key. The waker
dirties a separate saved-frame line by setting the return value to zero.

The [first experiment](baseplace/relays.csv) kept all code paths.
`refbase` uses the original layout. `linebase` aligns the object to 64 bytes
and regroups the fields at the existing widths. `packbase` narrows the CPU
index and affinity mask to fit the shared wait state in one line and moves
the saved bases to the next line. `msrref` and `msrpack` run the corresponding
images with the feature masked. The aligned variants use 1,920 bytes per
thread instead of 1,888. Four pairs per topology, 180 boots total.

| CPUs | Relay p50, original / grouped / packed | Packed p99, masked / enabled | [Mixed IPC](baseplace/contend.csv), original / packed, million ticks | [Independent IPC](baseplace/channels.csv), original / packed, million calls per billion ticks |
| ---: | --- | --- | --- | --- |
| 2 | 6,209 / 5,639 / 4,707 | 10,670 / 9,665 | 1.76 / 1.61 | 2.68 / 2.78 |
| 4 | 7,089 / 6,260 / 6,555 | 10,601 / 9,792 | 4.74 / 3.93 | 4.04 / 4.74 |
| 8 | 7,378 / 7,352 / 6,877 | 9,779 / 13,886 | 8.57 / 9.14 | 7.79 / 8.35 |

The gains on two CPUs did not settle the issue on eight. A [second
experiment](wakebase/relays.csv) compares ordinary saving (`refret` and
`packret`) with preparing the result locally before publishing a wait
(`ownret` and `ownpack`). The ordered path already initializes the return
value before rescheduling. A timeout or cancellation still overrides it.
`msrret` masks the instruction feature on `refret`. `stashlate` instead
moves the base save after FXSAVE. There are two pairs per topology and
144 boots. These trials distinguish code effects without identifying
a particular hardware cache event.

[Independent IPC](wakebase/channels.csv) reached 8.57 million with
`ownpack` at eight CPUs. Relay p99 changed from 11,481 on `packret` to
9,382 at eight and from 9,815 to 7,139 at four. On the original layout
local result preparation alone regressed the four-CPU IPC rate and
two-CPU relay tail. Delaying the save improved the [mixed workload](wakebase/contend.csv)
and [services](wakebase/streams.csv), with lower two-CPU independent IPC
throughput. Compare the combinations with the original system before
selecting a layout.

## Wake result and layout choice

Keep the packed first cache line and local success result. Retain the
early save. The [240-boot confirmation](wakecheck/relays.csv) pairs
the T1 kernel (`t1wake`), direct bases alone (`directwake`), the selected
combination (`packedwake`), its masked control (`msrwake`) and the later
save on the same layout (`latepack`). Two boots per topology, original
T1 archive and driver throughout. The aligned thread object adds 3 KiB
for the fixed 96 slots. Affinity is still a 64-bit user value. The
kernel validates it before narrowing to the supported CPU set.

| CPUs | Relay p99, T1 / direct / selected | [Dispatch p99](wakecheck/dispatch.csv), T1 / selected | [Cross rate](wakecheck/channels.csv), millions, T1 / selected | [Echo and tmpfs](wakecheck/streams.csv), million ticks, T1 / selected |
| ---: | --- | --- | --- | --- |
| 2 | 12,056 / 20,234 / 8,324 | 1,065 / 930 | 2.67 / 2.76 | 12.82 / 12.40 |
| 4 | 12,886 / 9,504 / 6,821 | 1,066 / 932 | 3.73 / 3.89 | 13.44 / 12.85 |
| 8 | 12,089 / 11,192 / 9,100 | 1,310 / 1,127 | 7.63 / 8.51 | 13.30 / 12.89 |

The selected [mixed IPC](wakecheck/contend.csv) intervals are 1.71,
3.88 and 8.75 million. T1 used 1.70, 4.07 and 8.95 million. The later
save gave faster four-CPU independent IPC but longer relay tails at
two and four and a longer mixed interval at eight. [Shared receiver](wakecheck/fanin.csv)
throughput at eight CPUs is still 0.8% below T1. The comparison with
direct bases alone changed sign between topologies. Eight-CPU grants
p99 rose 8.1% against direct bases with one loss in two pairs.

At eight CPUs the selected relay p99 beats the previous best of 9,382.
The [IPC beside thread churn](wakecheck/interference.csv) rate is 4.46
million. It beats the accepted pre-T1 figure by 6.3% and trails the best
4.87 million by 8.5%. Its p99 exceeds T1 in this series by 16.8%, with
one loss in two pairs. Keep that workload and fan-in as separate
controls in the scoped admission experiment. The selected production
build also contains the independent ELF placement fix, so its volume
gets a separate identity.
