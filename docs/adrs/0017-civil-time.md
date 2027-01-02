# ADR-0017 — Give civil time to an independent user service

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

The scheduler already exposes a [monotonic clock](../benchmarks/coordination/README.md)
for waits and deadlines. Applications also need UTC. An administrator can
step that clock backwards. Doing so must leave every existing scheduling
deadline intact. Device knowledge belongs in a replaceable driver.

## Decision

Run a manifest-managed RTC service with a delegated I/O lease for the
q35 clock. Use the [QEMU UTC convention](https://www.qemu.org/docs/master/system/qemu-manpage.html)
and the compatible [RTC register semantics](https://www.analog.com/media/en/technical-documentation/data-sheets/DS12885-DS12C887A.pdf#page=18).
Require stable samples outside updates. Decode hardware mode, validate
every calendar field and bound all attempts. Treat malformed or absent
hardware as unavailable. Do not spin through an update.

The root holds the stable service port, I/O resource and one shared
page. The manager grants the service hardware use and page write access.
Applications receive read access to the page. Only an authorized sender
can request a new hardware sample or set software UTC. A single atomic
publication relates UTC to the current monotonic epoch. Readers compute
time locally. Service replacement keeps the last valid publication
and any operator adjustment. Failed sampling leaves it unchanged.

Use this source for hosted civil time. Calls made before the first valid
sample report an error. Expose the precision of the local counter
separately from the accuracy of the hardware sample. Keep XCBP unchanged.
The shell must remain available when the service is absent.

## Alternatives

A boot adapter could provide a single timestamp. It would need a new
handoff field and a second owner for later corrections. A request on
each read would serialize ordinary clients. Kernel CMOS access would
couple time policy to a particular platform device.

## Consequences

A manual change affects the current boot's software clock. Resampling
the RTC restores the hardware time. Preserve monotonic elapsed time
across both operations. Check startup, read-only grants, invalid input,
permission failure, service death, manager adoption and both directions
of adjustment under KVM. The initial source has one-second granularity.
Plan network synchronization, including NTP, only after networking
exists. There is no network dependency in the current clock.
