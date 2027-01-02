# Hosted runtime boundary audit

This review records the state at `7288d30` and the separate L4 thread
candidate. Follow [the libc roadmap](libc.md) for later integration.
[ADR-0015](../adrs/0015-libc.md) assigns one owner to each runtime
resource. A successful header probe alone establishes no runtime contract.

## What works

- The kernel owns task identity, collection, mappings, wait queues and
  opaque register state. Keep ordinary kernel code integer-only under
  [ADR-0014](../adrs/0014-extended-state.md). A Clang 23.1.7 probe of
  `<span>` with the kernel flags still reaches long double declarations
  in `<limits>`. Keep the workaround local to freestanding targets.
- [The CRT](../../user/runtime/runtime.cpp) installs variant II TLS,
  initializes modules and runs exit callbacks. The C adapter provides
  writable arguments and empty environment vectors. The existing KVM
  checks cover C allocation, time, main entry and native thread collection.
- The separate pthread candidate shares thread identity, wait words and
  callbacks. Its final worker returns to user space to finalize the
  process. Confirm this with the detached worker joining the initial
  thread. Recheck nested once rollback, key deletion, COW fork and
  notification after TLS destruction in the integrated guest.

## Resolve before widening the public API

1. **Isolate the actual build.** In [xmake](../../xmake.lua) the hosted
   samples use a sysroot but the C runtime itself uses `-Ilibc/include`.
   Under its flags a probe of `<cstring>` bypassed libc++'s wrapper.
   Put target C headers after compiler resource and C++ headers. Check
   target dependencies for the CRT, libraries and consumers. Keep kernel,
   firmware, early loader and host tools on independent flag sets.
2. **Test declarations through linking.** Extend
   [the checker](../../scripts/check_sysroot.py) beyond two samples and
   isolated includes. Link calls or address references for each documented
   family with compiler builtins disabled for those probes. Inspect final
   undefined symbols, archives, relocations, TLS, program headers and DSO
   dependencies. Keep a standalone consumer without checkout headers.
   At review time `<vector>` and `<format>` reached a missing `mbstate_t`,
   and an atomic wait reached an unresolved steady clock. Require an
   explicit supported locale and encoding subset. Leave wide I/O, locale
   switching and time zones outside the published contract until tested.
3. **Separate allocation policies.** The shared
   [operators](../../user/runtime/operators.cpp) exit with status 125 on
   failure. Link probes failed for `std::nothrow`, `std::get_new_handler`
   and a replacement scalar new combined with library delete. Supply one
   replaceable hosted operator family over the existing heap. Test zero
   size, overflow, over-alignment, sized delete, handler retry and
   allocation failure. Distinguish reservation failure from physical
   exhaustion on first touch. The latter can stop the process today.
4. **Make cleanup failure observable.** Clang's generated code ignores
   failed `__cxa_atexit` and `__cxa_thread_atexit` registration. The
   [callback lists](../../user/runtime/callbacks.cpp) allocate per entry.
   Choose a reliable reservation or explicit failure path for compiler
   hooks while keeping C `atexit` fallible. Inject allocation failure
   before global and TLS registration. Test normal exit and stream
   flushing separately from raw exit and faults. During fork, quiesce
   application locks and in-flight constructors. The heap and callback
   snapshot guards only protect their own state.
5. **Keep limits explicit.** Archive launch names occupy 32 bytes and
   command tails 160, including terminators. Whitespace splitting cannot
   represent arbitrary argv or envp. Keep these bounds local to the shell
   protocol. Use counted vectors for future exec and diagnose overflow.
   Test per-process task and handle budgets separately from the launch
   grant count, default stack size and local IPC batch size.

## Gate exceptions and shared libraries

Unsigned 128-bit division already needs `__udivti3`. Bring in target
compiler-rt builtins and record exact source digests and licenses.
The installed host libc++abi archive depends on host syscall, pthread and
fortified C entry points. Build LLVM components against the target sysroot.

Start with an opt-in hosted static PIE. Enable RTTI and unwind metadata
through every frame that can unwind. Validate DWARF records, cleanup,
rethrow, guard abort, allocation failure and thread-local exception
state. Keep one implementation of guards, TLS callbacks and operators.
Reserve forced unwinding for a separately tested cancellation contract.

[The user loader](../../include/xc/elf/prepare.hpp) supplies main image
program headers. They can be absent from mapped loads. Require a readable
header table and validated unwind bounds before relying on them. The
[sealed interpreter context](../../include/xc/elf/link.hpp) currently
describes startup TLS and constructors. Add module load bias and header
views before cross-DSO unwinding. Verify shared type identity, relocations,
constructor order, per-module finalization and live TLS lifetime before
supporting unload. Keep the kernel independent of these policies.
