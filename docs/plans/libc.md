# Plan for a libc port

## Objective

Build a POSIX-facing runtime above the [native ABI](../specs/runtime.md)
without tying the microkernel to a Linux syscall table or a particular libc's
private layouts. Preserve the native C++ library for services and applications.

## Steps

- [ ] Select a first libc after evaluating a source port of musl and an
      xCore-specific implementation against the same C and POSIX smoke suite.
      Audit licensing and toolchain support before importing any code.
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

The current milestone covers native prerequisites. A libc port needs its own
conformance results. Native tests do not establish POSIX or libc compatibility.
