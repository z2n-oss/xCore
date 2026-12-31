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
`-cpu host,-fsgsbase` versus `-cpu host`. Check the reported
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
