# ADR-0009 — Delegate device ranges and interrupts with capabilities

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

The original [service boundary](0002-user-services.md) put UART programming
in a user process. The kernel still selected a particular UART, opened a
fixed I/O port range and sent one interrupt line to a designated driver.

## Decision

Give the initial process a non-transferable system handle. Its rights cover
process creation and management, power control, port creation, boot file
access and hardware allocation. Require a matching handle at each privileged
operation. Distinguish the right to send to a port from the authority to bind
it or issue new badged handles. Keep explicit memory grant attenuation.

Identify an I/O port range or interrupt input with an independent capability.
The initial process reserves these objects and grants a driver only the right
to use them. The driver inspects the range, enables access on its own task
and acknowledges an interrupt by handle. Each delivery carries the handle
and line number. The kernel masks the route until acknowledgement. It
rejects overlapping reservations, including aliases after ACPI routing.

On x86-64 the dispatcher updates the CPU's TSS I/O bitmap when the active
range changes. Closing the active handle or reclaiming the task clears
access and releases its lease. A new instance can claim the original
resource without recreating the reservation. Fork excludes device holders.

Serialize the lease transition with scheduling state. Drain residents
outside that critical section while the VM guard excludes re-entry.
On enable, reserve the lease first. On close, hold it until the drain
finishes, then resolve the handle again. Launch and allocation requests
check authority before touching user memory and recheck it under scheduler
ownership after copying. No scheduler ticket covers a user-memory fault
in those operations.

## Alternatives

A named privilege bit for each service would couple kernel releases to
device policy. Mediating every I/O instruction with a syscall would allow
finer tracing while adding a transition for every device register access.

## Consequences

The user-space policy must decide which images may receive each resource.
An application can inspect only its own handles. The first implementation
supports a single active port range per process and legacy ISA lines on
q35's first I/O APIC. Platform timers, interrupt controllers, emergency
diagnostics and machine power control remain in the architecture layer.
MMIO delegation, DMA isolation and PCI interrupt support require separate
mechanisms.
