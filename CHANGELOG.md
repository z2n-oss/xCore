# Changelog

## Unreleased

## 0.2.0 - 2027-01-02

This development release adds a persistent [ext2 root](docs/specs/ext2.md),
[local login](docs/specs/identity.md) and 23 independent [native commands](docs/specs/coreutils.md).
The [first boot guide](docs/guide.md) covers host prerequisites and enrollment.

### Upgrading from 0.1.0

Rebuild the kernel, services and applications together with
`xmake build -r system disk`. The native startup and file protocols have
changed. Both launchers now share
`.xcore/system.img`. They update the firmware partition and preserve the
root. Use `accounts` and then `enroll USER` on a fresh disk. There is no
default password. Use `XCORE_DISK=none` for a diskless development session.
Temporary files still disappear on reboot.

### Added

- Run file, text and identity tools as separate C++26 programs from
  `/boot`. Launch with a command name, `run` or `bg`. Jobs inherit an
  immutable argument and working-directory record, the creation mask and
  a protected [subject](docs/specs/subjects.md). The shell retains login,
  directory changes, job control and recovery.
- Save users, groups and private home directories. A replaceable issuer
  verifies passwords with salted Argon2id. Hidden input, backoff, account
  disablement and a console lease protect one interactive login.
  Both writable file owners enforce directory search, Unix permissions,
  group inheritance and sticky removal.
- Build a GPT system disk with `xmake build disk`. A user-space
  [virtio-blk driver](docs/specs/block.md) uses [PCIe assignment](docs/specs/pci.md),
  DMA translation and remapped interrupts. The ext2 service supports
  sparse files, links, renames, unlink while open, explicit checkpoints
  and dirty-volume protection. The [FAT32 service](docs/specs/fat32.md)
  remains available in a separate test configuration.
- Use a native [C sysroot](docs/specs/libc.md) with standard entry, mutable
  environment, per-thread errno, memory allocation, conversions, time,
  [streams](docs/specs/libc-io.md), [pthreads](docs/specs/threads.md),
  file metadata and reentrant user and group lookups. Descriptors share
  [open descriptions](docs/specs/descriptors.md) across duplication and fork.
- Enable the [LLVM runtime build](docs/specs/libc.md#hosted-c26) for
  containers, strings, standard threads, formatting, floating-point
  conversion, allocation exceptions and unwinding across shared libraries.
  The optional [Bash probe](docs/benchmarks/bash-probe.md) checks two
  upstream configurations. Neither has linked an interactive shell.
- Read adjustable UTC from a [supervised RTC service](docs/specs/services.md#civil-time).
  Monotonic deadlines remain independent of operator changes.
- Track references through [service leases](docs/specs/capabilities.md#service-leases).
  Owners can detect final release even on process death. Exclusive sparse
  storage retains service state across replacement. Shared mutexes wake
  waiters after owner exit.

### Changed

- [tmpfs](docs/specs/tmpfs.md) grows by demand and releases unused pages.
  The [ext2 owner](docs/benchmarks/storage/root.md) reuses one page of clean
  metadata under an exclusive device grant. [FAT32](docs/benchmarks/storage/README.md)
  can resume a verified cluster walk.
- File owners return identity, size and permissions at open. The
  [command study](docs/benchmarks/system/coreutils.md) compares process
  launch costs and the reduction in metadata requests.
- [Handle tables](docs/specs/capabilities.md) preserve sparse generations
  on fork and retire references in bulk. Launch and IPC share grant
  checks. Owner guards lend a checked view for batched operations.
- Native [formatting and diagnostics](docs/specs/diagnostics.md) share a
  bounded writer, validate literals and erase disabled logs at compile
  time. Panic output stays independent. [Pools and range indexes](docs/benchmarks/templates/README.md)
  share algorithms across storage types.
- Guest tests and benchmarks require KVM by default. Select
  `XCORE_ACCEL=tcg` explicitly for software emulation. Interactive
  launchers retain automatic fallback.

### Fixed

- Incomplete `write` and `append` commands leave existing contents intact.
  Copying through an alias refuses to truncate the source. An empty
  file contributes no extra serial output.
- A boot device can be reassigned after firmware clears bus mastering on
  its upstream bridge. DMA stays isolated throughout the transition.
- An obsolete long name cannot attach to a reused FAT directory entry.
  Rejected VMA insertions leave the original full inline index intact.
- C programs requesting GNU, BSD or default extensions see the
  case-insensitive comparisons in `string.h`. The task growth check
  links the same handle table destructor as the kernel. File service
  and libc link order is independent of checkout order.

## 0.1.0 - 2027-01-02

This first development release boots to a serial shell on x86-64 QEMU
q35. The [first boot guide](docs/guide.md) includes commands for both
images and a service recovery exercise. The native ABI can change.

### Added

- Build a FAT32 firmware volume or a self-contained EFI application
  with xmake, Clang and LLVM. Both use the versioned [xCore Boot
  Protocol](docs/specs/boot.md). KVM is the preferred accelerator.
  Multi-threaded TCG is available as a fallback.
- Run C++26 applications and services in separate address spaces.
  The [microkernel](docs/architecture.md) provides CPU-local preemptive
  scheduling, affinity, address waits, capability checks and interrupt
  delivery. Task storage grows on demand. Resource quotas are explicit.
- Submit asynchronous requests and replies through per-thread rings.
  Use full request tickets, deadlines, cancellation, bounded queues,
  one-shot replies and reduced-rights memory grants.
- Map sparse private and shared memory, seal permissions, take
  copy-on-write snapshots and fork. [User-space ELF loading](docs/specs/runtime.md#constructing-a-process)
  supports fixed executables, static PIE and a native interpreter with
  shared libraries, TLS, RELRO, constructors and destructors.
- Use the [native C++ runtime](docs/specs/runtime.md) for thread
  creation, synchronization, allocation, checked diagnostics and
  [structured coroutine scopes](docs/specs/runtime.md#asynchronous-scopes).
  A validated KVM clock supports nanosecond deadlines with CPU-local
  one-shot alarms.
- Manage processes, stop a foreground job with Ctrl+C and access files
  through the user-mode serial console. The shell starts independently
  of tmpfs and Echo. Files under `/boot` are read-only. Writable tmpfs
  data survives service replacement and disappears at reboot.
- Configure dependencies, readiness, restart limits, one-shot and
  periodic work in the [service manifest](boot/services.conf).
  [Manager replacement](docs/specs/services.md#replacing-the-manager)
  preserves healthy processes, ports, operator intent and active jobs.
  Use `fg` to resume observation after a prolonged interruption.
- Run [host contracts and KVM tests](docs/verification.md) for both
  boot paths, parallel execution, resource reclamation and live fault
  recovery. Inspect [historical measurements](docs/benchmarks/baselines.md)
  and the [release comparison](docs/benchmarks/coordination/integration/README.md#release-comparison).
- Publish the source and documentation under the [Apache License
  2.0](LICENSE) with attribution to [Z2N Open Source](NOTICE).

### Fixed

- Aborted process construction releases reserved resources. Resident
  snapshots honor reduced permissions. Mailbox grants stay private
  until delivery. Receiver exit cancels unread requests.
- Manager recovery reconciles launches and exits by generation,
  restores pending deadlines and keeps the foreground exit status.
  An interrupted administrative request reports an unknown outcome.
  Check `ps` or `svc status NAME` before issuing another command.
- Native fork coordinates the allocator and callback registry. Worker
  exit releases callback records and the joining thread reclaims the
  guarded stack and TLS allocation.
