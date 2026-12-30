# ADR-0001 — Boot x86-64 through UEFI on headless QEMU

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

The [first xCore system](../specs/xcore.md) needs a reproducible way to boot
and interact in headless environments, including those without access to KVM.

## Decision

Target QEMU's q35 machine with OVMF and COM1. Use KVM for primary
development and verification. Keep multi-threaded TCG as a software fallback. Use the x64 UEFI removable
media path. Keep firmware interaction in the boot layer. Follow the
[UEFI boot services contract](https://uefi.org/specs/UEFI/2.10/07_Services_Boot_Services.html)
when obtaining the memory map, retrying a stale map key and handing control to
the kernel.

## Alternatives

Direct kernel boot would shorten the development cycle but skip the firmware
handoff. A legacy BIOS boot sector would require a separate mode transition.
Neither tests the requested UEFI boot path.

## Consequences

The local toolchain can exercise the primary target. Target-specific code must
be kept separate from portable kernel mechanisms and services. Hardware and
other architectures need their own bring-up and validation. Measurements
under TCG describe this test environment only.
