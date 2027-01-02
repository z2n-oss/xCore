# Hosted runtime boundary audit

The review began at `7288d30`. [ADR-0015](../adrs/0015-libc.md)
assigns one owner to each runtime resource. The [sysroot guide](../specs/libc.md)
lists build commands and the [roadmap](libc.md) tracks later stages.

## Findings and changes

| Original assumption | Current boundary and evidence |
| --- | --- |
| A successful host header probe implied guest support. | Build target archives from pinned LLVM sources. Use separate sysroots for offline and LLVM builds. Compile public C headers independently from C and C++, inspect their dependencies and check the final ELF files. The LLVM build rejects even an accidental dependency on the host libc++ headers. |
| The native allocation operators could serve all C++ programs. | Keep the [native operators](../../user/runtime/operators.cpp) in freestanding programs and the offline bootstrap library. Only the optional hosted build provides the standard operator family. LLVM libc++ calls xCore allocation functions. [Tests](../../tests/libc/exceptions.cpp) exercise over-alignment, throwing and non-throwing failures, handler retry and array allocation. |
| A constructor always completes successfully. | A failed static initializer releases its guard and can run again. `std::call_once` and `pthread_once` use a common [per-flag protocol](../../libc/src/thread/once.hpp). The tests cover C++ exception rollback and a pthread leaving a nested initializer. |
| All cleanup belongs to the main thread. | [Pthreads](../specs/threads.md) reuse native thread IDs and wait words. Language TLS cleanup precedes key destructors. The last participant runs process finalizers. A detached worker can join the original thread. |
| The main executable is the only source of unwind tables. | [The loader](../../include/xc/elf/prepare.hpp) checks mapped table bounds. The CRT publishes read-only startup module information. Each ELF image owns a hidden DSO identity. A single exception runtime unwinds in both directions across a shared library. |
| Host time, locale and process APIs are available. | Thread deadlines use the native monotonic clock or one civil-time conversion. The RTC service supplies calendar time. Only the C and POSIX locale names are supported. The environment initially contains a single null pointer. |

The four-vCPU KVM libc check covers C and C++ entry, clocks, allocation,
file descriptors, stdio and [thread cleanup](../../tests/libc/threads.c).
With `--llvm_runtimes=y` the same check adds floating-point conversion,
[exceptions](../../tests/libc/exceptions.cpp), [shared library unwinding](../../tests/libc/cross.cpp),
[standard threads](../../tests/libc/threaded.cpp) and [library algorithms](../../tests/libc/hosted.cpp).
The loader, storage and mixed-workload KVM runs passed with those targets enabled.

## Remaining work

- A virtual reservation can succeed and a later page fault can still
  exhaust physical memory. A throwing allocation only handles failures
  reported before the allocator returns. Define resource policy and
  test exhaustion independently of invalid or unrepresentable sizes.
- Clang ignores failure results from compiler-generated destructor
  registrations. The [callback lists](../../user/runtime/callbacks.cpp)
  allocate per entry. Preserve the fallible C `atexit` API. Test global
  and TLS registration failures before claiming reliable finalization
  under allocation pressure.
- Use counted arguments and environment vectors at the future exec
  boundary. Archive launch names and command tails still occupy 32 and
  160 bytes including terminators. The bootstrap command parser splits
  whitespace. Those constraints belong to the launcher.
- Quiesce application locks and constructors around fork. The allocator
  and callback snapshot guards cover their own state only. Forced
  unwinding, unloading a DSO with live TLS, dynamic loader mutation and
  C++ propagation across freestanding frames require separate contracts.
- Expand [link probes](../../scripts/bash_probe.py) and conformance checks
  with each supported family. The full upstream header set includes APIs
  that still lack a target implementation. Wide I/O, a full math library,
  locale switching, time zones and filesystem support remain open.
- Keep ordinary kernel code integer-only under [ADR-0014](../adrs/0014-extended-state.md).
  Clang 23.1.7 still reaches long double declarations in `<limits>` from
  `<span>` with the kernel flags. Keep that workaround local to
  freestanding targets.
