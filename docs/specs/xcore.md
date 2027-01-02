# xCore

## Goal

The first release includes [user-mode program construction](../adrs/0008-linking.md)
and [replaceable service management](../adrs/0012-root-recovery.md).
The root holds stable resources. A manager fault must preserve healthy
services, independent applications, foreground job identity and tmpfs
data. The shell can query interrupted management operations and reattach
to its existing foreground job without starting another process.

Deliver an interactive baseline for a general-purpose operating system that can
grow toward desktop and server workloads. Favor reliability and modularity while
keeping common operations fast. Make C++ a first-class application language.
Leave room for future POSIX support without assuming the Linux ABI.

## Scope

Build the system with C++26, C, assembly, Clang/LLVM and xmake. Target
x86-64 on a QEMU q35 machine with UEFI firmware. The full interaction must work
over the serial port without a display or hardware virtualization.
Keep xmake in charge of the build graph, packaging and test targets. Host
scripts can use Python or Bash for validation, experiments and analysis.
Deliver a bootable image, commands to run and test it, and English documentation.
Build both the [FAT32 firmware volume and the single-file EFI application](boot.md#single-file-boot).
Graphics, networking and hardware deployment are deferred. The
[system disk](../adrs/0023-root-volume.md) combines a FAT32 EFI System
Partition, an unused Microsoft Reserved Partition and an ext2 root on
one GPT device. Keep a diskless configuration for volatile workloads.

Keep address spaces, threads, scheduling, authority checks, IPC, interrupt
delivery, initial static ELF loading and atomic process construction in
the microkernel. Run application loading, process management
policy, device drivers, filesystem owners, identity and the shell in user space.

Use process-local capability handles to authorize communication. Prioritize
asynchronous queues and event loops so a service can handle multiple clients
without dedicating a thread to every connection.

Load native static and dynamic ELF64 programs and provide a C++ user library.
Follow the [runtime specification](runtime.md) for VM, fork, linking and TLS. The internal
ABI can evolve. Provide asynchronous submission, one-shot replies, event waits
with timeouts, explicit backpressure on bounded queues and transfer of shared
memory handles with reduced rights.
Use per-thread submission and completion rings for batching and nonblocking
reaping. Keep file and driver operations in user protocols. Compare single
and batched IPC in the same test environment.

Expose typed APIs and scope-bound ownership in C++. Keep the syscall boundary
independent of C++ object layouts and name mangling so that another runtime or
a future POSIX adapter can share the underlying mechanisms.

Support SMP from the first delivery. At least two virtual CPUs must be able to
run user threads concurrently. Applications need thread creation, joining,
synchronization and CPU affinity. Provide page allocation and reclamation and
let processes explicitly share memory under capability control.
Provide a CPU mask per thread, address-based wait and wake operations in the
kernel, and mutexes and condition variables in the user library.

Give CPUs ownership of their ready queues and deadlines. Keep local
handoffs free of global locks. Batch cross-CPU work and release retired
resources only after outstanding users have finished. Compare changes on
KVM with two, four and eight CPUs, including contention, sustained throughput
and tail latency. Use the software emulator for fallback correctness checks.

Mount [ext2](ext2.md) at `/` through an isolated [block driver](block.md).
Keep [volatile files](tmpfs.md) at `/tmp` and a read-only view of the
startup archive at `/boot`. A tmpfs restart within the same boot retains
acknowledged writes. Rebooting creates a fresh RAM tree and preserves
checkpointed disk files. Retain the [FAT32 service](fat32.md) in its
own disposable test environment.

Provide [local accounts](identity.md), password verification, groups
and one trusted serial login. Enforce directory search and file modes
in each owner using the admitted [subject](subjects.md) and a read-only
session projection. Separate account administration from file access.
Preserve the recovery console if mounting or authentication fails.

Keep root authority, stable ports, backing objects and recovery records
in the initial user process. A replaceable manager supervises the serial
driver, file services, issuer and shell and restarts them on failure.
Complete calls interrupted by server death with an explicit error.
Let clients submit new work to the replacement.

Use a validated boot manifest to describe long-running services, one-shot jobs
and periodic jobs. Compile it into the archive independently of the kernel and
supervisor. Support dependency ordering, explicit readiness, graceful shutdown,
timeouts, limited retry with backoff, status queries and manual controls.
Leave service watchdogs and request-triggered activation for later work.

Keep device identity and policy in user space. Authorize port ranges and
interrupt inputs through explicit capabilities, with hardware access revoked
on release. Use indexed kernel queues and address lookups. Allow independent
kernel operations to run on multiple CPUs and verify overlap under load.

Keep the shell small. Use independent native C++ tools for file
operations and account inspection. The console retains session control
and launches native programs. Porting a full shell such as Bash,
implementing its language and providing Linux ABI compatibility are outside
this delivery. The [application plan](../plans/users-and-shell.md)
tracks GNU Bash, Readline and broader multi-user support alongside the
recovery console.

## Acceptance criteria

- A user can boot under TCG to a user-mode serial shell, launch standalone programs,
  work with files and observe recovery from a service failure.
- Two vCPUs independently schedule and preempt user work. Boot messages alone
  do not establish that both processors execute user code.
- Threads with disjoint affinity masks make progress on the selected processors
  and synchronize access to shared data. Two processes can exchange data
  through an explicitly granted region.
- Queue multiple requests before receiving replies. Observe saturation, a
  timeout, rejection of a duplicate reply and a denied writable mapping of a
  read-only grant. Subsequent valid operations still succeed.
- From the shell, an authenticated user can create and list directories,
  create, read, modify and delete files, and see an error when trying
  to edit a boot file.
- On a [private system disk](../plans/root-volume.md), verify enrollment,
  login, credential inheritance, creation masks, private homes, group
  access, logout and isolation from revoked sessions. Check that a dirty
  volume or damaged account database preserves the console and cannot
  reopen first enrollment.
- A user fault reports its cause to the supervisor and leaves independent
  processes running. A service crash leaves no indefinitely blocked request.
  Restart tmpfs after a successful write and read the same bytes.
  Reboot and verify that the temporary file is gone while a synchronized
  ext2 file remains. Check the closed volume with `e2fsck -fn`.
- Automated headless runs cover end-to-end commands, fault injection,
  reclamation and SMP stress. Record IPC throughput, latency percentiles and
  a scheduling baseline with the test configuration. TCG timings are
  observations, with no fixed performance threshold.
