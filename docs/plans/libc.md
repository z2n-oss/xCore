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

## Thread pointer

On x86-64 the current compiler uses FS-relative TLS accesses. The native
CRT sets the self pointer at FS:0 and places static TLS before it. The
kernel restores the thread pointer across a switch and treats the data it
points to as opaque. The event loop and coroutine executor can store their
bindings in TLS like other C++ objects. They never reserve the segment
register for transport. A different libc does not remove the compiler's
need for a per-thread base.

## Steps

- [ ] Define a versioned list of supported C and POSIX source interfaces.
      Start with freestanding C programs and compare observable behavior
      with a reference implementation. Test C and C++ inclusion separately.
- [ ] Provide a target triple, sysroot, C-compatible declarations, errno
      translation and CRT entry objects. Convert startup data to argc, argv,
      envp and auxiliary entries such as page size, program headers, interpreter
      base and entry address. Keep dynamic linker metadata process-local.
- [ ] Adapt the TCB, TLS module directory, errno and pthread keys. Keep the
      thread pointer in FS.base and carry event-ring pointers through the
      thread entry contract. Verify initialization, destructor ordering and
      thread-specific values on multiple processors.
- [ ] Build malloc, mmap, mprotect and munmap on the VM API. Define file
      mappings with a pager protocol. Test shared offsets, truncation, short
      reads, permission transitions and allocation failure.
- [ ] Provide a user-space descriptor table with open file descriptions,
      dup/close semantics, close-on-exec, pipes and terminal sessions.
      Translate poll/select waits into service events and deadline handling.
- [ ] Complete exec, wait status, signal delivery, cancellation and atfork
      handling. Reinitialize per-thread event state in the child. Specify the
      behavior of inherited locks and vanished threads.
- [ ] Integrate unwind support and a hosted C++ standard library. Exercise
      exceptions, TLS across DSOs, allocator pressure and C linkage.
- [ ] Gate the first shell port on tests for process groups, terminal control,
      child collection, pipelines, redirection and signals.

## Verification

The current milestone covers native prerequisites. Publish conformance
results per supported interface before claiming C or POSIX compatibility.
Build the same smoke-test sources against the target sysroot and run the
resulting xCore programs in KVM.
