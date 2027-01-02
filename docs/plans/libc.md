# Native libc and source compatibility

## Objective

Prefer a small native libc over the [xCore ABI](../specs/runtime.md). The
target is to recompile application source using documented C and POSIX APIs.
The system can change its syscall records, thread control block and library
internals during development. Existing Linux binaries, symbol versions and
the private layouts of glibc or musl are outside the compatibility contract.
No port of a particular libc is a prerequisite.

Keep C++ a first-class client. The native C++ and C interfaces should share
the CRT, TLS setup, allocator, loader and async services. Translate status
values to `errno` at the C API boundary. Keep typed errors and ownership
inside xCore. A C declaration, its types and the behavior applications
observe are part of source compatibility.

## Prerequisites for files and hosted code

Follow the [resource and storage gates](resources.md) before publishing
file APIs. Keep descriptor numbers and POSIX blocking policy in libc.
Keep native clients on the same asynchronous service protocol. Apply
the [hosted boundary audit](hosted-audit.md) to allocation, initialization,
thread exit, failure and unwinding independently of file support.

## Thread pointer

On x86-64 the current compiler uses FS-relative TLS accesses. The native
CRT sets the self pointer at FS:0 and places static TLS before it. The
kernel restores the thread pointer across a switch and treats the data it
points to as opaque. The event loop and coroutine executor can store their
bindings in TLS like other C++ objects. They never reserve the segment
register for transport. A different libc does not remove the compiler's
need for a per-thread base.

## Implementation stages

Follow [ADR-0015](../adrs/0015-libc.md). Keep targets, dependencies,
flags, installation layout and sample programs in xmake. Initially use
the unmodified Clang driver and the existing x86-64 ELF target. Package
the SDK and propose a dedicated target triple after testing the ABI.

- [x] **L1. [Native sysroot](../specs/libc.md).** Export headers, archive and startup objects
  through an explicit xmake target. Support standard C and C++ main,
  argc, writable null-terminated argv and envp, per-thread errno, C
  allocation and process termination. Translate the existing native
  launch data in the CRT. Leave stack, rings, hooks, heap and TLS with
  their existing owners. Keep a path for program headers, entry,
  page size and interpreter metadata without teaching the kernel libc.
  The hosted C23 and C++26 samples passed `system/libc` on four KVM
  CPUs. The C and C++ header checks passed with only target headers,
  the compiler resource directory and the installed libc++ headers.
  The current command protocol supplies an empty environment.
- [x] **L2. Core C.** Add memory and string operations, character
  classification, integer and numeric conversion, bounded formatted
  output, stream primitives and time. Share memory primitives and
  service requests. Check termination, range and errno, partial I/O,
  unexpected EOF, interrupted operations and allocator failures.
  The [stream subset](../specs/libc-io.md) passed the four-CPU
  KVM case and independent C and C++ header checks. Host
  `snprintf` comparisons covered 41,244 cases. Wide conversions,
  scanf, time zones and a full buffering policy remain later work.
- [x] **L2 byte strings.** A host ASan and UBSan build matched
  `strstr`, `strspn` and `strcspn` on 1,194,226 pairs. The set included
  exhaustive binary strings through lengths 11 and 7, 150,000 seeded
  pairs with varied alphabets and one long periodic match. KVM
  `system/libc` passed C23 and C++26 qualifier checks, bounded copies,
  tokenization, duplication and error messages on four CPUs.
- [x] **L2 conversions and nonlocal jumps.** [Integer conversion](../../tests/libc/convert.c),
  the C locale, calendar normalization, sorting, binary search and nested
  C jumps passed the four-CPU KVM checks. Header isolation passed with a
  staged sysroot. Sanitized host comparisons covered 65,536 byte pairs,
  256 environment combinations, 1,400 sorts and 14,000 searches. The
  nonlocal jump tests covered eight threads, callee-saved registers,
  zero and negative returns and the current floating-point environment.
- [x] **L2 time.** Use [a replaceable user RTC service](../adrs/0017-civil-time.md)
  with stable UTC publication and administrative adjustment. Verify a
  missing or stale hardware sample, service replacement, forward and
  backward clock changes and independent monotonic waits. Defer NTP
  until a network stack is available. Host checks cover malformed samples,
  encoding modes and a complete Gregorian cycle. KVM covered service and
  manager replacement and reads after stopping the driver on two CPUs.
  Four CPUs passed local reads, denied application adjustment and a
  monotonic sleep in the C client.
- [x] **Thread foundation for L4.** An independent process exit code
  keeps an opaque join value intact. Eight-CPU KVM covered detached
  creation, exit before and during join, a concurrent detach, stale
  identifiers, TLS cleanup and two rounds of full resource return.
- [x] **L3. Hosted C++ library.** Build the [opt-in LLVM sysroot](../specs/libc.md#hosted-c26).
  The four-vCPU KVM guest exercises strings, containers, algorithms,
  ranges, formatting and 128-bit arithmetic. Public C headers passed
  standalone checks in C and C++ with target-only library inputs.
  Keep the offline build for bootstrap and native services.
- [ ] **L4. Threading and descriptions.** Adapt pthread operations,
  keys, synchronization and standard C++ threads to native threads,
  TLS, mutexes, waits and absolute clocks. Provide user-space descriptors,
  shared open descriptions, duplicate and close semantics, terminal and
  file operations, VM protection, anonymous and file mappings. Specify
  file offsets, truncation, writeback, lifetime and error handling.
- [x] **L4 standard threads.** Check libc++ workers, condition variables,
  futures and exit ordering with native pthread keys and clocks. Test
  once retry, concurrent readers, floating environment inheritance,
  COW key snapshots and worker-local exception state.
- [x] **L4 native pthread adapter.** Reuse native IDs, collection and
  wait words for joinable and detached threads. Run key cleanup after
  language TLS and let the final thread complete process exit. The four-CPU
  libc and mixed tests and eight-CPU SMP test passed under KVM, including
  the initial thread leaving before the last worker. See [thread
  contracts](../specs/threads.md) for limitations.
- [x] **L4 open files.** Implement [stable port leases](../adrs/0018-service-leases.md).
  Prove binding requires a live delivered request for the correct port.
  Test simultaneous close and arm, duplicate and inherited references,
  cancellation, failed creation, final release on process death, stale
  slots, unlink and rename over an open file. Recreate the same name,
  replace the service and its manager, then verify retained contents
  and eventual storage reuse. Leave unrelated IPC off this path.
  See [the R7 checks](resources.md#dependency-order-and-gates) and
  [supported interfaces](../specs/descriptors.md).
- [x] **L5 startup libraries.** Build selected target compiler-rt builtins,
  libunwind, libc++abi and libc++ from one verified LLVM release. Check
  exceptions and RTTI within a static PIE and across a DSO, allocation
  failure, TLS destruction, initializer retry and callback ownership.
- [ ] **L5 complete runtime.** Integrate dynamic loading and unloading,
  filesystem and remaining stream support. Close the [hosted audit
  findings](hosted-audit.md#remaining-work). Keep source revisions and
  license notices with distributable artifacts.
- [ ] **L6. POSIX applications.** Add signals, pipes, child collection,
  exec, process groups, terminal sessions and control. Check atfork,
  inheritance, close-on-exec, interruption, async signal safety and the
  child's thread state. Verify pipelines, redirection, foreground
  control and group shutdown before accepting interactive job control.
  The [upstream Bash probes](../benchmarks/bash-probe.md) now reach
  `signal.h`. Keep [native commands](../specs/coreutils.md) and the
  recovery console independent. Reentrant account queries use the
  identity service. Continue with directory streams and real process
  control over [protected credentials](../adrs/0021-credentials.md).

## Verification

Maintain a versioned source contract as interfaces land. Distinguish
compile-only support, linkable functions, runtime coverage and unsupported
operations. Test plain C and C++ separately against the staged headers.
Use reference builds for defined behavior only. Verify that no host C
headers, startup objects, Linux libraries or Linux interpreter enter
the guest link. Inspect the actual program headers, DSO dependencies,
relocations, unresolved imports and instruction set. Exercise programs
under KVM including startup failure, thread and process cleanup,
allocation errors and service loss. Compare allocations and system
transitions with native equivalents. Claim compatibility only for the
tested subset. Keep the [architecture checks](foundations.md) current.
