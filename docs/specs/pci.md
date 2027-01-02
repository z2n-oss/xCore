# Assigned PCIe devices on q35

This profile follows [ADR-0020](../adrs/0020-storage.md). The kernel
recognizes PCIe, MSI-X and VT-d. Device IDs and protocols belong to user
space. PCI configuration writes, raw physical addresses and interrupt
tables stay private to the kernel.

## Discovery

Use a dedicated PCIe root port per candidate on segment zero. The root
port must cover a single secondary bus with a single-function endpoint
at device zero. PCIe provides the required function-level reset on
this topology. The direct q35 root-bus virtio device did not expose it.
The subset rejects legacy endpoints, other PCI bus topologies and ambiguous
device selection. There is no hotplug support.

Read checksummed ACPI MCFG and DMAR tables. Accept one remapping unit
that covers the root port by scope or covers the whole segment. Require
the correct I/O APIC source ID, interrupt remapping, queued invalidation,
read and write drain and a usable counter. Unsupported descriptions leave
PCI assignment disabled. The console can use the original ISA route.

Firmware may clear bus mastering on the upstream bridge of a boot disk
at ExitBootServices. Retain its decode and range checks. With VT-d
active, disable and mask the endpoint, validate the private bus and
restore the bridge forwarding bit with readback. The endpoint can
only resume DMA after it has an attached domain.

Check firmware-assigned BARs with decoding disabled. Require a power-of-two
size, natural alignment, a matching bridge aperture and no overlap with RAM,
boot storage, controllers or an earlier device. Use supervisor-only uncached
mappings, including for 64-bit BARs above the direct mapping. Check the
MSI-X table and pending bits separately. A driver cannot map or access
them through a register operation.

## Translation

[VT-d](https://cdrdv2-public.intel.com/774206/vt-directed-io-spec%20.pdf)
starts with no DMA permissions. Firmware devices receive no implicit
identity domain. Each live function gets a private legacy context and a
three- or four-level second-stage table. The bus selects its nonzero
domain within this profile. Use a contiguous I/O virtual range above
4 GiB to avoid the interrupt request window. Only a nonexclusive shared
region with read and write grants may back that range. Only the function
owner may request access. The first profile supports one such window per
lease. The driver can partition it into rings and data buffers. The driver
must populate the region first. A hole aborts construction before publication
without committing any new pages to a sparse object.

The initial process selects a unique vendor and device pair with
[`pci::claim`](../../include/xc/pci.hpp). It can pass a transfer-only
handle to a delegated launcher. The assigned driver receives use authority.
`enable` binds the owner and returns a line for event matching. Configuration
reads and checked register accesses require this exact process and handle.
The caller must pass a readable, writable and nonexclusive region to
`map_dma`. Closing that region handle does not drop the translation's pin.
Rearm through `acknowledge` only after draining device completions. PCI
configuration I/O ports are never available as raw port grants.

Interrupt entries check all 16 requester bits. ISA and MSI-X entries use
separate vectors. Publish tables and flush noncoherent cache lines before
invalidating cached translations. A single controller queue serializes
administrative updates. Doorbells and interrupt acknowledgement do not
touch that queue.

On release, mask MSI-X, disable bus mastering and initiate
[function-level reset](https://docs.amd.com/r/en-US/pg213-pcie4-ultrascale-plus/Resets).
Remove translations and interrupt authority. Drain reads, writes and
cached entries before dropping the region reference or table pages.
An unconfirmed drain quarantines the resources. Check the remaining
100 ms reset interval on the next acquisition. Only the incoming driver
has to wait for reset. No timer work is required when the device remains
idle. Invalidation still polls under the controller update lock, with a
100 ms failure bound. A nonresponsive unit can delay other administrative
transactions. This is outside the ordinary sector path.

## Evidence

`topology-contracts/xapic` checks ACPI source coverage, malformed
capabilities, register extents and interrupt-table exclusion.
The two-CPU KVM probe with a split interrupt controller found a
high BAR at `0x300000000000`, observed VT-d translation, queued
invalidation and interrupt remapping enabled, and used the serial shell
to read counters and shut down. With remapping withdrawn, the shell
also accepted shutdown. These addresses describe the experiment only.
