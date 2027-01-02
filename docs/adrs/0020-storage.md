# ADR-0020 — Isolate storage devices and separate durable volumes from tmpfs

- **Decided on** 2027-01-02
- **Supersedes** [ADR-0003](0003-tmpfs-lifetime.md)

[ADR-0023](0023-root-volume.md) supersedes the default mount layout. Keep the device isolation and FAT32 recovery rules below.

## Context

A single metadata page and 64 pairs of data pages couple the old tmpfs
directory capacity, maximum file size and recovery format. Raising those
numbers preserves the coupling. The FAT32 volume used to boot UEFI is
read-only transport. The system now also needs a separately writable
volume, an isolated block driver and a recovery console that works when
any storage service is missing.

## Decision

1. Preserve a volatile root with `/tmp` and a read-only archive at
   `/boot`. Give tmpfs an explicit sparse storage budget. Allocate
   metadata and file data on demand, reclaim unused physical pages
   and rebuild lookup indexes from committed identities after restart.
2. Give a user driver a scoped PCI function, its own DMA address space
   and a remapped interrupt. Require [VT-d](https://cdrdv2-public.intel.com/774206/vt-directed-io-spec%20.pdf)
   translation and interrupt source validation. Validate register ranges,
   pin DMA targets, revoke bus access, drain translations and fence device
   access before recycling frames or permitting a new owner. The kernel
   must never interpret disk requests or filesystem structures.
3. Run a modern [virtio-blk](https://docs.oasis-open.org/virtio/virtio/v1.3/virtio-v1.3.pdf)
   driver in a separate address space. Require platform DMA translation.
   Use asynchronous queues and MSI-X. Only authorized clients receive
   the block protocol. A driver without working isolation fails closed.
4. Mount a separate FAT32 data volume at `/data`. Support long names,
   directories, reads, writes, rename, unlink, explicit sync and clean
   restart. Mark the volume dirty and flush before changes. Flush data
   and metadata before recording a clean state. On a dirty mount keep
   writes disabled. Refuse invalid structures. Never auto-format a
   damaged disk. Ordinary starts preserve an existing data image.
5. Route from a caller's namespace to the selected service using
   [explicit authority](0019-resources.md). The driver and volume
   services can fail independently of the console. Shutdown drains
   the filesystem before stopping the driver.

## Alternatives

Port I/O can avoid DMA but cannot exercise modern queue isolation.
Unrestricted PCI configuration or direct guest-physical DMA would
let a user driver write memory it does not own. Sharing a boot image
with the mounted filesystem would tie installation to application data.
A private journal would impose a separate recovery format on FAT32.

## Consequences

The first target is [q35 with Intel IOMMU and split interrupt controller](https://www.qemu.org/docs/master/system/invocation.html).
There is no unrestricted fallback. A dirty filesystem may need offline
repair. Detecting an interrupted write does not guarantee transactional
recovery. Recovery after a process failure and persistence after a
machine reset have different tests in the [acceptance plan](../plans/resources.md).
