# Native resources and storage

## Scope and review

Apply [the resource model](../adrs/0019-resources.md) and
[storage boundary](../adrs/0020-storage.md) before exposing libc file
descriptors. Preserve the existing guest gates and [baseline history](../benchmarks/baselines.md).
Run independent work on the [hosted audit](hosted-audit.md) in parallel.

[The root and login gates](root-volume.md) extend this first storage
sequence with a GPT disk, ext2 at `/`, local accounts and file modes.
The FAT32 driver remains available on an isolated test volume.

The historical review at `7288d30` found these gaps.

| Existing boundary | Risk | Next owner |
| --- | --- | --- |
| One filesystem endpoint, short inline paths and an implicit root | Clients cannot select independent mounts or distinguish lookup from authority | User namespace and service grants |
| 64 tmpfs slots, one page per file, 129 backing pages and one bitmap word per directory | File size, object count and recovery layout depend on one constant | Retained sparse store under a memory policy |
| File operations use names directly | An open can follow a replacement. A missing close leaks detached storage | Stable service leases and object-level protocol |
| Per-process handle table and a COW fork | Copying writable position state silently splits an open description | Shared description and descriptor-local flags |
| Firmware-only FAT32 support | No guest block driver, DMA isolation, writable persistent volume or sync operation | Kernel isolation, user block and filesystem services |
| A shared freestanding new operator and exit hooks | Hosted failures bypass handlers or skip cleanup | One allocator, different C++ front ends and verified unwind support |

## Dependency order and gates

- [x] **R1. Lifetime mechanism.** Bind, query and retire leases using delivered
  requests, the original stable port and full generations. Verify stale
  tokens, wrong authority, allocation rollback, duplicate opens, fork,
  death, concurrent watch and close, rebinding and event pressure.
  Host IPC ran the actual lease code under ASan, LeakSanitizer and
  UBSan. It covers failed allocation, cancellation, generation reuse,
  fork, coalescing, delayed notification and 128 arm/close races.
  R7 exercised the same lease rules on detached files in both services.
- [x] **R2. Volatile storage.** Give the store a sparse retained memory
  object. Check populate and discard at an exclusive mapping, revoke
  translations before release and enumerate backed pages on restart.
  Grow across the old file and slot limits, release at low water, recover
  committed updates, verify sparse offsets, rename and failures. Keep a
  fixed-size page or transfer as a local operation boundary.
  The [VM interface](../specs/runtime.md#exclusive-sparse-memory) passed
  host rollback at each allocation boundary with 2, 512, 513 and
  2,147,483,685 logical pages. KVM `system/requests` and `system/volume`
  verified exclusive mapping, reattachment, enumeration and zero on reuse.
  The [integrated service](../specs/tmpfs.md) passed host publication and
  KVM recovery. On four CPUs, fill, crash, drain and repeat with 257
  siblings, a 20,511-byte grant and a 1 TiB sparse offset returned
  exactly 52,246 free pages, three regions, 40 handles and zero outstanding
  requests in this build. The test compares the observed warm counts.
  Two CPUs passed the recovery console and reboot checks.
- [x] **R3. Hardware protection.** Parse ACPI and enumerate PCI resources.
  Verify ownership, register bounds, source identity, domain construction,
  interrupt remapping and DMA unmap ordering. Negative cases cover
  missing translation, invalid or overlapping capabilities, disallowed
  MMIO, malformed ranges and unauthorized clients. Require actual KVM
  DMA and interrupt completions on a separate q35 test disk.
  The firmware decoder passed `topology-contracts/xapic` with the two
  DRHD coverage modes, invalid scope lengths, aliasing and truncation.
  The KVM firmware supplied an explicit device list and I/O APIC source.
  An absent or unsupported unit yields no device grants. PML4 slot 509
  holds supervisor-only, non-executable MMIO mappings checked against
  the handoff and usable RAM. KVM without a DMAR still passed
  `system/libc`. [PCIe discovery](../specs/pci.md) on a dedicated root
  port verified high BARs, queued invalidation and serial interrupts
  with remapping enabled. Four CPUs also booted with assignment support.
  Host ASan, UBSan and leak checks covered the PCI owner, MSI-X vector
  exhaustion and reuse, full-width register results, DMA grant rights,
  last-handle reset and explicit firmware scopes. Two-CPU KVM with
  remapping disabled or the unit absent left the driver inactive,
  kept the disk byte-identical and ran a command from the console.
  With both enabled, an independent q35 trace covered 834 IRTE lookups
  for requester 0x0100, index 16, vector 80, and no DMA fault.
- [x] **R4. Block operations.** Negotiate modern virtio, validate queue
  bounds and completion ownership, handle full queues and device reset.
  Exercise reads, writes, flush, interruption and driver replacement.
  Protect client storage until completion. Avoid message copies of sectors.
  [Block contracts](../specs/block.md) passed host ASan, UBSan and leak
  checks. Two-CPU KVM passed checked DMA into a private device region,
  32-sector round trips, eight simultaneous transfers, flush, client
  replacement and complete image comparison. The first comparison
  detected OVMF's NvVars file. A private flash snapshot removed those
  writes without weakening the byte comparison.
- [x] **R5. FAT32.** Exercise long UTF-8 names, multi-cluster files,
  subdirectories, deletion, rename and replacement, exact data after a
  clean reboot and read-only behavior on a dirty mount. Test read/write
  failure and malformed images offline. Verify the data image separately
  from the two boot artifacts. Never write to a user's disk during tests.
  The [FAT32 service](../specs/fat32.md) passed host sanitizers and
  four-CPU KVM. Three boots covered a 4,609-byte binary with a long
  Unicode name, rename across directories, a detached live grant
  during separate filesystem and block driver failures, sync, orderly
  shutdown and read-only recovery after unclean shutdown. Both FAT
  markers were checked from the host. This gate does not assert
  atomic recovery of arbitrary interrupted edits.
- [x] **R6. Composition.** Route through the caller's grants. Preserve
  paths across mount boundaries, restrict cross-volume rename and test
  a client without a mount. Share submission, reply decoding, ownership,
  cancellation and deadlines with EventLoop and coroutine consumers.
  Retain the recovery console without a disk or a working filesystem.
  Routing, mount denial, private paths and recovery passed
  `system/storage`, `system/requests`, `system/volume`, `system/services`
  and `system/mixed`. Host ASan and UBSan covered the shared sparse
  backing. Coroutine transfers share the codec and keep their own
  grants until the terminal event. Both success and deadline paths
  passed in the mixed workload.
- [x] **R7. POSIX view.** Integrate libc descriptor and stream candidates
  only after their backing services work. Check open-unlinked lifetime,
  dup, independent opens, fork sharing, concurrent append and seek, close
  racing I/O, death, replacement, stale reuse and exact resource return.
  [Open descriptions](../specs/descriptors.md) passed host ASan, UBSan
  and leak checks including sparse allocation up to INT_MAX. Four-CPU
  KVM passed real fork, interrupted shared ownership, manager and service
  replacement, missing services, open-unlinked reads and writes, and
  cross-volume rename rejection. Two consecutive fault and drain cycles
  returned 52,196 free frames, three regions, 40 handles and zero
  outstanding requests in the R7 image. The check compares warm counts
  each run. [M3](users-and-shell.md) now has account checks and a
  physical path snapshot. Directory leases remain open.

## Evidence and stop conditions

Use a throwaway image for each destructive or interrupted scenario.
Keep an untouched copy of its starting metadata. Compare memory use
and latency before growth and after reclamation. Compare small operations
and long sequential transfers, mixed clients, queue pressure and a
separate held-out distribution. Measure shared state, throughput and
tail latency together. For a reproducible regression isolate its owner
and retry a general solution. End an experiment once the relevant
mechanism and trade-off are understood. Reuse unchanged artifact and
input pairs. Keep optional acceleration separate from functional gates.
