# Interrupt delivery and time

## Questions and decision criteria

1. Can a device event be masked and acknowledged while a driver is
   busy, without taking the interrupted process's VM or task lock?
   Keep the hardware controller lock around its shared register and
   lease state only. A CPU-local retry may retain a line number. Test
   deferred delivery, repeated edges, masked rearm and replacement with
   the same numeric handle. Run service recovery and live serial input.
2. Can all CPUs read one calibrated monotonic timeline without a shared
   writer? Keep durations in milliseconds at the existing call boundary.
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
