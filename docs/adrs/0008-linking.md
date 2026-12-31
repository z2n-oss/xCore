# ADR-0008 — Split executable loading and native dynamic linking

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

The [runtime](../specs/runtime.md) must support independent programs and shared
libraries. C++ thread-local objects, constructors and a future libc need
a predictable contract. Firmware-specific logic should end at XCBP.

## Decision

Share an immutable ELF64 program-header reader across the host, adapter,
kernel and user linker. Choose a profile for each role. The kernel selects a
free aligned range for position-independent images and maps the main program
and its requested interpreter. It handles base-relative relocation for static
images, including the linker itself.

The native interpreter resolves the initial dependency graph in user space.
The native CRT owns TLS and startup and termination callbacks. Pass the startup
record and both ring addresses in registers. Let the runtime install its own
thread pointer in FS.base. Provide alignment, load bias and program-header
information so another runtime can construct its own metadata.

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

## Consequences

Startup can use the archive before the file service is running. Static
programs are independent of the interpreter. Dynamic programs must be built
for the native startup ABI and supported x86-64 relocations. A future libc
can adapt its startup objects, thread layout and POSIX-facing entry points
independently. See the [port plan](../plans/libc.md).
