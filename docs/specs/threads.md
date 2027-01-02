# Threads in the xCore sysroot

[The C interface](../../libc/include/pthread.h) and libc++ use the
[native thread and TLS runtime](runtime.md). A `pthread_t` is the
generation-checked native thread ID. There is no second scheduler,
process-wide join table or helper thread.

## Creating and collecting a worker

A worker consumes a small startup record before calling the entry point.
Join or detach claims collection once. A detached attribute takes effect
before publication. A successful join returns the full pointer value,
including all ones. A competing collector can see `EINVAL` while the
claim is live or `ESRCH` after the ID has been withdrawn. Self-join and
cycles report `EDEADLK`. The kernel retains the payload until the final
CPU assignment has left it.

Returning from a pthread entry function calls `pthread_exit`. An explicit
exit first makes unfinished once initializers retryable. The CRT drains
C++ thread-local destructors, then thread-specific key destructors.
The initial thread can release its separately mapped TLS with the exit.
The last participant keeps its TLS and runs normal process finalization
with status zero. Raw termination and process faults bypass user cleanup.

## Synchronization and keys

- Normal mutexes use the native atomic word and address wait. Recursive
  and error-checking mutexes also track the owner. Condition waits capture
  the sequence before unlocking and reacquire the mutex on timeout. Always
  recheck the predicate while holding the mutex.
- Read-write locks allow recursive readers. The last owner wakes
  contenders. Continuous reader traffic can postpone a writer.
- Relative libc++ waits use the monotonic clock. Absolute real-time waits
  take one civil clock sample before blocking. Later wall-clock adjustments
  do not retime that wait. The C interface returns a clock error directly
  and preserves `errno`.
- A key and its installed bindings each hold a reference to the key record.
  Threads allocate bindings on first use. Deletion suppresses future
  callbacks. It cannot stop a callback already selected by another thread.
  Synchronize final deletion with new uses of the key. A destructor sees
  an empty binding and may set a new value for a later pass. Cleanup runs
  at most `PTHREAD_DESTRUCTOR_ITERATIONS` passes.
- Follow the [native fork boundary](runtime.md) for locks and initializers.
  The child inherits the caller's key values and gets a new ID. A sibling's
  bindings remain in the snapshot and can pin storage until process exit.

This subset covers creation, collection, keys, once, mutexes and condition
variables. Thread cancellation, robust mutexes, custom stack attributes
and forced C++ stack unwinding on explicit `pthread_exit` remain outside
the current implementation. Return normally from C++ callables to destroy
automatic objects.

## Guest checks

[threads](../../tests/libc/threads.c) exercises key deletion and rearming,
nested once recovery, deadlines and collection. Its `last` mode makes a
detached worker join the initial thread and prove that a process exit
callback ran. Its `solo` mode checks the default final status.
With [LLVM enabled](libc.md#hosted-c26), [threaded](../../tests/libc/threaded.cpp)
mixes pthread and standard C++ workers. It tests key isolation across
fork, inherited floating-point state, synchronization and notification
after TLS cleanup.
[The native SMP test](../../user/tests/smp.cpp) races exit and collection.
