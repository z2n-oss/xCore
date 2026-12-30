# Native memory and executable runtime

## Goal

Support native C++23 and a future libc runtime on the same process, VM and
event mechanisms. The ABI may change during initial development. The first
adapter for a foreign runtime will target POSIX source compatibility.

## Scope

- Give each process its own set of virtual intervals. Choose an aligned
  address automatically or reserve a requested free range without replacement.
  Allow partial protection changes and unmaps, guard pages, explicitly shared
  objects, demand-zero allocation and private copy-on-write snapshots.
- Resolve user page faults and kernel access to user buffers with the same
  permission checks. Preserve the contract for a future user pager.
- Support a process fork with a child return value of zero, a parent-visible
  PID, a wait operation and independent thread event queues. Preserve the
  caller's register context, TLS, private mappings and capabilities. Only the
  caller survives as a thread in the child. Explicit shared mappings remain
  shared. Private writable pages diverge on the first write.
- Parse x86-64 ELF64 using program headers. Handle static ET_EXEC, static
  position-independent ET_DYN and PT_INTERP. Load dependencies, resolve
  symbols and relocate shared objects in a native user-space dynamic linker.
  Provide static thread-local storage for the initial load graph. Run
  constructors before use and destructors at normal termination.
- Keep the kernel independent of libc data structures. Pass the argument,
  submission and completion addresses in RDI, RSI and RDX at thread entry.
  The runtime sets FS.base to its thread pointer. IPC makes no assumptions
  about the object at that address.

## Acceptance criteria

- Touching an anonymous page materializes it. A duplicate fixed request fails
  without changing its contents. Split a region, protect and unmap part of it,
  and continue using both surviving ends. Refuse write access beyond the
  original grant or simultaneous write and execute permission.
- Run a child that writes private and shared state, submits IPC and exits.
  The parent waits, sees only the shared update and recovers resources.
  Verify both user stores and kernel copies into private pages.
- Launch examples of all three executable forms. Verify a transitive shared
  dependency, a relocated data pointer, a function call into a shared library,
  constructor ordering and thread-local initial values and separation.
- Missing dependencies and malformed inputs produce bounded errors. Continue
  running the shell and other programs.
- Run pinned threads that maintain distinct TLS, communicate via the event
  loop and exercise synchronization under timer preemption.

Runtime loading after startup, a deployed pager, the full POSIX process
contract, porting Bash and porting a third-party libc remain future work.
