# xCore

## Goal

Deliver an interactive baseline for a general-purpose operating system that can
grow toward desktop and server workloads. Favor reliability and modularity while
keeping common operations fast. Linux ABI compatibility is optional.

## Scope

Build the system in C++23 and assembly with Clang/LLVM and xmake. Target
x86-64 on a QEMU q35 machine with UEFI firmware. The full interaction must work
over the serial port without a display or hardware virtualization.

Keep address spaces, threads, scheduling, authority checks, IPC, interrupt
delivery and basic image loading in the microkernel. Run process management
policy, the serial driver, the file system and the shell in user space.

Use process-local capability handles to authorize communication. Prioritize
asynchronous queues and event loops so a service can handle multiple clients
without dedicating a thread to every connection.

Support SMP from the first delivery. At least two virtual CPUs must be able to
run user threads concurrently. Applications need thread creation, joining,
synchronization and CPU affinity. Provide page allocation and reclamation and
let processes explicitly share memory under capability control.

Expose read-only boot files and a writable RAM file system with directories.
Starting the OS again creates a fresh writable tree.

Keep the shell small. Use it as a console for launching native programs,
managing files and exercising the system. Porting a full shell such as Bash,
implementing its language and providing Linux ABI compatibility are outside
this delivery.

## Acceptance criteria

- A user can boot under TCG to a user-mode serial shell, launch standalone programs,
  work with files and observe recovery from a service failure.
- Two vCPUs independently schedule and preempt user work. Boot messages alone
  do not establish that both processors execute user code.
- Threads with disjoint affinity masks make progress on the selected processors
  and synchronize access to shared data. Two processes can exchange data
  through an explicitly granted region.
- From the shell, a user can create and list directories, create, read, modify
  and delete files, and see an error when trying to edit a boot file.
- Automated headless runs cover end-to-end commands, fault injection,
  reclamation and SMP stress. Record IPC throughput, latency percentiles and
  a scheduling baseline with the test configuration. TCG timings are
  observations, with no fixed performance threshold.
