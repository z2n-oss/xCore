# Changelog

## Unreleased

### Added

- [Native Coreutils](docs/specs/coreutils.md) run as independent C++26 programs. File operations, text output and identity queries use direct service grants. `echo` runs an application and `svc status echo` still names the echo service.
- Native launch records carry variable-length arguments and the working directory across process startup and fork. The kernel copies a bounded opaque context across page boundaries.
- File owners now return the opened object's size, permissions and identity with the lease. This removes a second lookup in `cat`, both metadata requests in `cp` and one request on account load. The FAT32 fixture also supports lease-based truncation.
- File clients resolve relative names against the inherited directory. A writable lease can clear its own tmpfs or ext2 file after an identity check, even if the name has changed.
- A replaceable identity service handles password authentication, enrollment, rotation, disabled accounts and persistent group membership. The C library provides reentrant user and group lookups.
- A session lease retires a lost console's credentials even after issuer replacement. Existing file leases retain their granted rights.
- The shell keeps trailing slashes and parent components for permission checks. `cd` uses the physical directory returned by the file owner.
- The native shell and child programs share creation mask semantics. Directory search, owner, group and sticky checks cover the root and temporary volumes.
- Native and C clients can create symbolic links and read back their exact contents on ext2.
- A control reader can collect hidden serial input in a short-lived memory grant. The UART arms the reader before displaying the prompt. Completions carry only the result.
- The C library now exposes file metadata, directory creation and removal, process umask, mode changes and hard-link requests. tmpfs checks discretionary permissions against the admitted session and retains them across restarts.
- A local account engine checks versioned records, group membership and salted Argon2id passwords. The pinned upstream C source is staged outside Git.
- The ext2 namespace resolves symbolic links with directory search checks, preserves hard links, and protects private account paths, homes and mount anchors.
- A sparse ext2 open-file catalog preserves unlinked inodes for outstanding leases and recovers them across owner replacement.
- A user-space ext2 volume library reads and writes standard inodes, indirect blocks, sparse files, symbolic links and directory records. Host tests check interoperability with e2fsprogs.
- `xmake build disk` prepares one GPT image with an ESP, reserved partition and ext2 root. Rebuilding an existing image updates the ESP only.
- The user-space [virtio-blk driver](docs/specs/block.md) exposes only the verified ext2 partition on the UEFI system disk. Both launchers share `.xcore/system.img`. Use `XCORE_DISK=none` for a diskless session.
- A FAT32 volume engine supports UTF-8 long names, directories, replacement, explicit sync and read-only dirty mounts. The [formatter](scripts/mkdata.py) creates fresh images exclusively.
- Exclusive EventLoop calls accept an absolute deadline and retire the outstanding request on timeout.
- An [optional LLVM sysroot](docs/specs/libc.md#hosted-c26) builds target libc++, libc++abi, libunwind and selected compiler-rt builtins. Hosted programs can use standard allocation failure handling, exceptions across startup libraries, standard threads, containers and formatting.
- Both C sysroots support mutable process environments with copied and borrowed entries, removal and explicit reset.
- The optional C runtime adds floating-point conversion and environment support. Both configurations share per-object read-write locks and initializer rollback.
- The [pthread adapter](docs/specs/threads.md) reuses native thread IDs, address waits and TLS cleanup. The final participant runs process exit callbacks.
- [C streams and formatted output](docs/specs/libc-io.md) support file and terminal I/O with checked lengths and per-stream locking.
- C programs can use integer conversion, calendar functions, the C and POSIX locale names, nonlocal jumps, sorting and binary search.
- [User-space file descriptors](docs/specs/descriptors.md) share open positions across duplication and fork. Replacing or unlinking a file preserves existing leases.
- A shared mutex releases a matching owner on abrupt thread or process exit and wakes blocked clients.
- A credential issuer can reserve a unique subject, publish its immutable state and install it on a consenting request. An explicit logout clears the subject.
- [Protected credential revisions](docs/specs/subjects.md) follow process and fork lifetimes. Listeners can check request provenance and use explicit, single-use launch consent.
- The optional [GNU Bash cross-build probe](docs/benchmarks/bash-probe.md) checks two pristine upstream configurations and reports missing target interfaces.
- [Multi-user isolation and application milestones](docs/plans/users-and-shell.md) cover protected credentials, login, GNU Bash and Readline.
- [PCIe leases](docs/specs/pci.md) gate register access, translated DMA and remapped interrupts for one driver at a time.
- The x86-64 firmware path checks explicit and segment-wide DMA remapping scopes and reserves an uncached MMIO window.
- The native C library adds byte string operations, C-locale comparisons and thread-local tokenization.
- [Pinned LLVM runtime inputs](docs/specs/libc.md#llvm-runtime-inputs) can be staged from a local archive or the upstream release.
- [Exclusive sparse memory](docs/specs/runtime.md#exclusive-sparse-memory) supports checked allocation, enumeration and discard across service replacement.
- [Service leases](docs/specs/capabilities.md#service-leases) let a listener track live client references across fork and process death.
- Native thread joins carry a full machine word. New threads can start detached and live or exited threads can be detached explicitly.
- An independent [RTC service](docs/specs/services.md#civil-time), shell clock controls and native C clocks. Operator changes preserve monotonic deadlines.
- Select diagnostic severity with `xmake f --log_level=...`. Disabled calls skip evaluation. Panic retains its own emergency output.
- A [native sysroot](docs/specs/libc.md) for C23 and C++26 programs, with a standard main entry, writable arguments, per-thread errno and the existing CRT and heap.
- [Clang and LLVM cost replay](docs/benchmarks/foundations/README.md) for xmake targets.
- [Post-release architecture and acceptance plan](docs/plans/foundations.md) and [native libc stages](docs/plans/libc.md).

### Changed

- The [smaller recovery shell](docs/benchmarks/system/coreutils.md) launches file commands in separate processes. Incomplete `write` and `append` commands leave the file unchanged.
- The [ext2 owner](docs/benchmarks/storage/root.md) reuses one page of clean metadata under an exclusive device grant. Writes and checkpoint barriers retain their ordering.
- The ext2 root replaces the separate FAT32 data mount. The [FAT32 service](docs/specs/fat32.md) remains available in isolated test images.
- Disk owners snapshot attached names before checking permissions. Queued requests have bounded admission and each admitted operation gets its own transport deadline.
- [FAT32 sequential I/O](docs/benchmarks/storage/README.md) resumes at a verified cluster. Recovery and chain truncation invalidate old positions.
- Guest checks and benchmarks require KVM by default. Interactive launchers retain automatic fallback. Set `XCORE_ACCEL=tcg` explicitly for software emulation.
- [tmpfs](docs/specs/tmpfs.md) grows and releases file and directory storage within a sparse memory budget. Open files survive name removal and replacement.
- [Ordered ranges and memory pools](docs/benchmarks/templates/README.md) share their storage logic. A rejected insertion keeps a full inline VMA index intact.
- Native [formatting](docs/specs/diagnostics.md) validates literals at compile time and shares a bounded writer across capacities.
- Fork preserves sparse handle generations without allocating every old capability page. Retiring private tables release references in bulk.
- Separate initial root authority from delegated rights. Use the same [memory grant checks](docs/specs/capabilities.md) for process launch and IPC.
- Task and routing guards lend a read-only view of the owners they hold. A batch checks coverage once per distinct process during discovery.

### Fixed

- The C sysroot exposes case-insensitive comparisons from `string.h` when a program enables GNU, BSD or default extensions.
- A PCIe boot disk can be reassigned after OVMF clears bus mastering on its upstream bridge. The endpoint remains isolated until DMA translation is installed.
- Reusing a short FAT directory record after an invalid long name cannot attach that stale name to a new file.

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
