# ADR-0008 — Split executable loading and native dynamic linking

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

The [runtime](../specs/runtime.md) must support independent programs and shared
libraries. C++ thread-local objects, constructors and a future libc need
a predictable contract. Firmware-specific logic should end at XCBP.

## Decision

Select the root executable in the boot adapter. The kernel validates
only a static ET_EXEC root, PT_LOAD extents, permissions and entry.
The native user library handles ordinary ELF images from a caller's
byte view. Select aligned virtual addresses, generate segment mappings,
prepare startup metadata and emit concrete writes for relative fixups
in static PIE and the interpreter. Seal completed RELRO ranges.

Submit one generic construction plan under a launch capability. The
kernel validates mappings, data sources, writes, permission reductions
and initial execution state in a private draft. Publish the PID and
first thread only after the entire transaction succeeds. The kernel
never interprets application formats, arguments, module names or TLS.
Use the same construction boundary for a future filesystem or exec
implementation. See the [migration checks](../plans/construction.md).

The native interpreter resolves the initial dependency graph in user space.
Search the [sorted archive](../specs/boot.md#boot-archive) by name.
Reserve demand-zero scratch space for the archive index and the objects
reachable from the executable. Construct only the latter. Discovery in
breadth-first order defines global symbol search. A second, iterative
walk with a cursor and parent per discovered object emits dependency-first
initialization order and terminates on cycles. The sealed context has
one record per loaded module. Discard scratch state after relocation
or roll back the mappings on an error.
The native CRT owns TLS and startup and termination callbacks. Pass the startup
record and both ring addresses in registers. Let the runtime install its own
thread pointer in FS.base. Provide alignment, load bias and program-header
information so another runtime can construct its own metadata.

The first thread allocates its storage after the linker has established
the template size. Subsequent threads can request an opaque, aligned
region alongside the guarded stack. Reserve and release both in a single
transaction. The kernel knows the extent and permissions. The runtime
owns the layout, template copy, FS initialization and destructors. The
[paired measurements](../benchmarks/coordination/threads/README.md)
cover the costs of mapping, first entry and reclamation.

Only normal return through the process entry point can close the process
callback list. Close it together with the last empty check so concurrent
registration either publishes an entry or observes failure. Keep TLS active
through module finalization. Give callbacks a detached function and argument
after freeing the registration record. This lets a worker exit from a
callback without requiring stack unwinding.

## Alternatives

A fixed user linker script would couple each executable to a particular
address plan. A kernel dynamic linker would need library search policy and
language runtime support inside the privilege boundary. Dedicating FS.base
to IPC would require a private compiler ABI for TLS.

### Thread pointer choices on x86-64

The deciding constraint is the code generated for ordinary C++.
Clang 23.1.7 compiling a single `constinit thread_local unsigned long`
with `--target=x86_64-unknown-none-elf -ffreestanding -nostdinc -fpie
-ftls-model=local-exec -O2` reads FS:0 and uses a TPOFF32 displacement.
The same input with emulated TLS calls `__emutls_get_address`. It would
require a lookup implementation and a way to find the current thread.
The [LLVM thread pointer](https://llvm.org/docs/LangRef.html#llvm-thread-pointer-intrinsic)
is target specific.

Passing a context as an ordinary argument is useful inside a batch.
Doing so everywhere requires control over every caller and library.
A reserved general register consumes a register across all calls and
requires compatible code generation at each boundary. Explicit FS or GS
address-space accesses are available for architecture-specific code.
They do not redirect compiler-generated TLS. The kernel already uses
GS for CPU-local entry state. Keep the x86-64 choice in the runtime
and architecture layer. Keep service protocol and IPC logic independent
of the thread pointer implementation.

## Consequences

Startup can use the archive before the file service is running. Static
programs are independent of the interpreter. Dynamic programs must be built
for the native startup ABI and supported x86-64 relocations. The planned
[native libc](../plans/libc.md) targets source compatibility. The CRT and
compiler already use FS-relative TLS. The scheduler preserves the base
independently of the C library chosen by an application.
