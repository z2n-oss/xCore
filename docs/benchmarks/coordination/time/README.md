# Interrupt delivery and time

## Questions and decision criteria

1. Can a device event be masked and acknowledged while a driver is
   busy, without taking the interrupted process's VM or task lock?
   Keep the hardware controller lock around its shared register and
   lease state only. A CPU-local retry may retain a line number. Test
   deferred delivery, repeated edges, masked rearm and replacement with
   the same numeric handle. Run service recovery and live serial input.
2. Can all CPUs read one calibrated monotonic timeline without a shared
   writer? Keep millisecond convenience calls and use absolute nanoseconds
   at the kernel boundary.
   Check saturation and ordering across migration. Compare elapsed guest
   time to a host steady clock. Retain a periodic mode on CPUs without
   a stable counter and run it with hardware acceleration too.
3. Compare periodic sampling, high-resolution reads with periodic wakeups
   and CPU-local deadline programming. Only a CPU can insert its own next
   wait. A remote cancel may leave an early interrupt. Never let that
   interrupt complete another wait early. Exercise pinned workers with
   a busy sibling, IPC deadlines, early cancellation and idle CPUs.
   Separate IRQ counts from involuntary context switches. Keep the
   scheduling quantum independent of the unit for measuring time.
4. Include mixed service traffic, shared receivers, unrelated addresses
   and CPU work. Compare with the recorded [endpoint](../endpoints/README.md)
   and [address-wait](../waits/README.md) results. Preserve raw timer,
   preemption and progress observations when selecting the default.

## Acknowledgement and delivery

An interrupt now [latches the line](../../../adrs/0009-device-authority.md)
and releases the APIC before attempting the owner gate. The owner,
lease and pending bit are checked together. The interrupted process can
keep its live address space. Read the local post and change queues with
the same rules as an ordinary wake. A busy owner costs a local retry
bit and potentially up to a maintenance interval plus gate contention.
No queue entry holds a device or process pointer. The controller lock
still serializes the hardware selector and route state.

The [host races](../../../../tests/host/devices.cpp) check acknowledgement
under an already held gate, masked rearm, duplicate retry, release,
pin aliasing and a replacement with the same numeric handle. A paused
retry resumes after reassignment. It must leave the new lease armed.
Two-CPU service failures, four-CPU request cancellation and eight-CPU
SMP with live serial revocation passed on the selected image.

[Console timings](serial.csv) use the same guest archive and a host
steady clock around a validated command through the next prompt.
Use the KVM placement in the [baseline guide](../../baselines.md).
Reverse two boots per image and size. In each boot warm each command
once and measure 64 requests before and 64 after `crash serial revoke`.
Verify the replacement's fault report first. With the C5 kernel
`50db042aea13` and the new kernel `cddd312673c6` the median phase p95
in microseconds was as follows.

| vCPUs | pwd | svc status serial | hello dialog |
| ---: | ---: | ---: | ---: |
| 2 | 286 → 267 | 927 → 926 | 602 → 605 |
| 4 | 272 → 273 | 935 → 932 | 620 → 633 |
| 8 | 285 → 258 | 947 → 912 | 637 → 626 |

All 4,608 timed commands completed. These include serial emulation and
host scheduling. The result supports keeping prompt responsiveness and
the stronger ownership boundary. It gives no isolated estimate of IRQ
handler cost.

## Clock source, alarm and policy

[Linux timekeeping](https://docs.kernel.org/timers/timekeeping.html)
separates reading a clock from scheduling a clock event. Its
[high-resolution timers](https://docs.kernel.org/timers/hrtimers.html)
order precise expiry times independently of periodic ticks. Zircon's
[relative duration conversion](https://fuchsia.dev/reference/syscalls/deadline_after)
illustrates how to carry one monotonic deadline through several waits.
xCore uses its existing intrusive heap, owner admission and native calls.

The initial 5 ms tick served three purposes. It supplied an inexpensive
shared clock, preempted busy threads and bounded the wait for another
expiry check. A reader could start a 1 ms sleep just before a tick and
return too soon. Equal deadlines also queued up on the same interrupt.
Use distinct rules for each purpose.

1. **Read elapsed time.** The boot CPU and every secondary CPU
   [sample the KVM source](../../../../kernel/arch/x86_64/kvm_clock.hpp)
   before going online. CPUID bit 24 on the KVM feature leaf advertises
   a flag. The actual guarantee is bit 0 in the
   [vcpu time record](https://docs.kernel.org/virt/kvm/x86/msr.html).
   Use the new MSR only if advertised, unregister it before reusing the
   32-byte startup scratch area and check the completed version. Require
   common multipliers and mutually consistent epochs to integer nanosecond
   precision. Bound each secondary startup sample by BSP readings.
   Reader code uses a fenced TSC and a widened fixed-point product on
   that common timeline. This assumes a fixed virtual TSC domain for
   the lifetime of this boot. Live migration between hosts would need
   a new contract. The [QEMU frequency leaf](https://github.com/qemu/qemu/blob/master/target/i386/kvm/kvm.c#L2333-L2348)
   was absent on the test host. A single PIT calibration also picked up
   emulated I/O and host descheduling. Neither supplies the shared scale.
2. **Request an alarm.** The owner tracks its programmed time. On
   insertion it needs to reprogram only for an earlier target. Removing
   a wait from another CPU never writes the APIC. At interruption the
   owner samples time once for both expiry paths, checks the full task
   identity, and rechecks the heap after dispatch. The current minimum
   and remaining slice decide the next alarm. Use the inverse Q32
   conversion with upward rounding for TSC deadline mode. With a stable
   clock and no deadline MSR, calibrate LAPIC countdown against measured
   elapsed time. Saturated countdowns wake to recheck. With no shared
   clock use periodic LAPIC and a BSP-published value. Positive relative
   waits include the width of one unknown interval in this last mode.
3. **Choose a new thread.** Keep a 5 ms scheduling quantum. A stale
   alarm alone cannot consume it. A newly runnable waiter can get a turn
   before the quantum ends. A CPU without a thread, retry or deadline
   stops taking periodic alarms on the stable clock. A canceled minimum
   or the remainder of the previous slice can generate a final check.

The [runtime contract](../../../specs/runtime.md#reading-execution-state)
has one absolute timeline. An IPC timeout leaves its outstanding ticket
intact. The service loop keeps one budget while discarding notifications
for clients that already left. Supervisor controls keep their start time
in the policy clock's own units and use unsigned elapsed time. Their
wrap test caught an incorrect conversion of a synthetic millisecond
epoch into nanoseconds.

## Isolating the changes

The [build manifest](builds.csv) identifies source patches, guest archives,
kernels and drivers. Use [paired medians](trials.csv) to follow changes
within each study. One cell is the median of nine iterations per boot
after warmup, pooled across the listed number of boots. Series use the
same q35 configuration and reversed order on the pinned host. Keep the
guest operation, placement and timing boundary constant when rebuilding
clients for changed native calls. Compare the matching kernel and user
archive together.

| Study | KVM boots | Question and finding |
| --- | ---: | --- |
| ticks | 180 | At eight CPUs `periodic` had 9 ms median p99 lateness. Reading a fine `counter` alone left 5.01 ms. Local one-shot `alarm` reached 11.1 µs. |
| read | 144 | Repeated service and address waits. Better PIT sampling in `steady` helped calibration but retained a 3.7–5.1% mixed-service cost. |
| budget | 135 | `native` carries absolute deadlines to avoid cumulative rounding. Converting every relative wait in the client and checking it again on entry slowed streams by 5.2–8.3%. |
| micro and fallback | 24 | `common` used the actual KVM scale and LAPIC countdown. With the KVM signature hidden the periodic fallback also passed. |
| hardware | 84 | With the same archive, hardware TSC deadlines (`msr`) reduced busy p99 lateness by 28–30% and short-wait median lateness by 36–44% against `common`. Keep this mode. |
| consumer | 144 | `coherent` merged CQ reads. `outline` also moved the slow path out of line. Restoring inlining at the caller recovered at most about one percentage point on streams. Drop both specializations. |
| relative | 90 | Convert durations once in the kernel. A ready CQ still needs no time read. Against `periodic`, streams overhead fell from 8.7/10.3/10.0% to 1.5/4.6/4.0%. |
| select | 162 | `local` shares the interrupt timestamp between expiry paths, skips countdown calibration in MSR mode and separates slice policy. Compare with both `relative` and `periodic`. |
| precision, lapic and coarsefinal | 24 | New 25, 100, 250 and 750 µs waits. Check expiry, a value mismatch, CPU changes and the three hardware modes. |
| external | 36 | Independent distributions A, B and C on 3/5/7 CPUs. No timing policy changed after seeing them. |

## Selected results

With a busy sibling, each timed worker alternated sleeps and empty
IPC waits around the former tick boundary and moved to another CPU.
For the short-wait study, each run used 96 absolute waits including
word timeouts. The table reports the median of per-run percentiles
in microseconds. These include delivery and scheduling. In particular
the short waits can encounter a parked vCPU.

| CPUs | [Busy p50 / p99](select/deadlines.csv) | [Short p50 / p99](precision/fine.csv) | Busy elapsed change | [Idle IRQs](precision/timers.csv) in 150 ms |
| ---: | ---: | ---: | ---: | ---: |
| 2 | 2.58 / 4.28 | 9.58 / 44.11 | −42.5% | 3 |
| 4 | 2.59 / 5.36 | 9.39 / 40.51 | −44.9% | 4 |
| 8 | 2.49 / 5.43 | 10.00 / 121.09 | −54.9% | 4 |

[Independent intervals](idle.csv) include the host steady-clock window
with command overhead and the guest fenced cycle interval. Host CPUID
leaf 0x15 gave 2.6112 GHz and CLOCK_MONOTONIC_RAW gave 2.61118 GHz.
The former 150 ms tick-based sleep could finish after 146.57 ms. Across
30 final TSC deadline samples the shortest cycle interval was 150.005 ms.
The eight-CPU IRQ median fell from 243 to 4. With no high-resolution
source, the corrected periodic implementation also cleared 150 ms
in the external reference runs. Its uncertainty costs up to another
interval plus scheduling latency. The final diagnostic driver observed
63 and 253 interrupts on 2 and 8 CPUs in this mode.

Repeat the normal pinned comparisons with `-cpu host`. Mask only the
deadline MSR with `-cpu host,-tsc-deadline`, then try
`-cpu host,-invtsc,kvm=off`. All three use KVM. Boot logs confirmed
84 TSC deadline, six countdown and six periodic starts on the selected
build across the last three rows of the study table.

## Costs and deletion review

The [timer lock samples](locks.csv) show no queued acquisitions in
the selected mixed service runs. Changing the lock would miss the
measured issue. A serializing time read and absolute conversion now
replace the former coarse load for timed blocks. The extra user time
read, user clock-page access and second conversion were avoidable.
The [streams comparison](select/streams.csv) still took 1.9/6.2/5.3%
longer against the paired periodic control, 4.2/5.2/3.5% against
Endpoints and 8.9/6.8/5.8% against the best earlier measurements.
[Independent channel rates](select/channels.csv) lost 1.8/4.9/1.3%
against the paired control. [Independent word waits](select/wait_parallel.csv)
cost 5.5/6.2/3.8% more overall even as [relay](select/relays.csv)
elapsed fell 43/64/66%. Keep precise deadlines and monitor these costs
through the runtime work.

[Shared receivers](select/workers.csv) lost 17.2% at four CPUs in the
pooled reading, with one loss in two pairs. Eight-CPU
[interference](select/interference.csv) lost 9.4% in rate and 43.4%
in p99 in this series. Other runs differed substantially in magnitude.
The [parallel memory control](select/parallel.csv) moved in both directions.
Do not infer a common cause for all tails. In the independent
[A](external/holdout_a.csv), [B](external/holdout_b.csv) and
[C](external/holdout_c.csv) series, p99 ranged from −4.6% to +4.0%
and throughput from −9.5% to +5.0% against the same control. Preserve
these regressions for cross-stage comparisons. Avoid per-workload
timing thresholds or polling adjustments.
