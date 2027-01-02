# Native memory and executable runtime

## Goal

Support native C++26 and a future libc runtime on the same process, VM and
event mechanisms. The ABI may change during initial development. The
[libc roadmap](../plans/libc.md) targets C and POSIX source compatibility
through a native implementation.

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
  about the object at that address. RCX carries the linker context on
  program entry and an optional storage address on worker entry.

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
contract and [interactive Bash](../plans/users-and-shell.md) remain
under development. The [native C sysroot](libc.md) already supports a
documented subset.

## Current native interface

### Capabilities

Own a handle with [UniqueHandle](../../include/xc/objects.hpp). Borrow it
with `get()` and transfer ownership with `release()`. A handle names a
generation of a process-local slot. Preserve all 64 bits across the
system call boundary. An interrupt event carries the complete device
lease in `correlation`. Its badge is reserved for service authorization.
A handle gives no allocation order or CPU affinity. Any thread in the process can close it. A mapping holds its own
reference, so a successful map survives a concurrent close.

`inspect(handle)` returns one consistent [HandleInfo](../../include/xc/abi.hpp)
or an error. On x86-64 the native `describe_handle` takes the handle in RDI
and returns the object kind or a negative error in RAX. On success the low
and high halves of RSI hold rights and badge. The halves of RDX hold the
first resource number and count, both zero for non-device handles. This
replaces the output pointer. Rebuild user programs with the kernel.

### Resource policy

A launch can set `tasks`, `handle_slots` and `inbox`. The last field
counts queued requests. A zero budget still permits direct delivery to
an idle receiver. A full inbox produces `busy` without consuming a grant.
Choosing 128 queued requests by default keeps the existing burst budget
independent of the CPU count.

Use `task_limits()` to read the process's own thread and direct-child
budgets. `restrict_tasks({threads, children})` can lower both atomically.
The initial thread counts. Collection releases a charge, so an exited
thread or child can still occupy a slot. Fork inherits the policy with
fresh usage counters. These are per-process limits. A process tree can
consume more in total. The integer representation sets the default range.

A zero thread limit is invalid. Raising a budget is denied, lowering it
past current use returns `busy`, and a creation past a budget returns
`limit`. Under that budget, failure to allocate storage returns
`no_memory`.

### Memory

The [VM records](../../include/xc/abi.hpp) use byte lengths, offsets and
addresses in 4 KiB units. Address zero selects placement. An exact address
must be free. A mapping may request a power-of-two alignment and a page-aligned
residue within it. This lets a loader preserve the congruence of the load
bias. For a nonempty TLS segment, both loaders also align the bias to
`PT_TLS.p_align`. The template can begin at a nonzero offset within that
alignment. Retaining that offset lets the CRT reproduce the linker's
negative offsets from FS. An empty segment adds no placement constraint.
The native constructor for a memory object takes a page count.

Use [Mapping](../../include/xc/objects.hpp) for whole-range ownership.
Release ownership to manage separate pieces with map_range, protect_range,
seal_range and unmap_range. A range edit checks for holes and preallocates
split records before changing any page. Access is none, read, read/write or
read/execute. A seal sets the ceiling of future protections on that mapping.
Closing an object capability leaves existing mappings alive.

The native `thread_create` call takes entry, argument, affinity word and
word index in RDI, RSI, RDX and the low half of R10. Bit 32 of R10
requests detached creation before publication. All other high bits are
reserved. R8 and R9 describe the private storage
length and alignment in bytes. Use a page multiple for length and a
power of two of at least one page for alignment. Zero length returns
a null storage pointer. A worker gets a single reservation in this order.

1. Optional aligned, demand-zero storage.
2. An inaccessible page, the stack, then a second inaccessible page.
3. Submission and completion pages.

Thread creation reserves these intervals before publication. User mapping
operations cannot change or detach them. A normal join releases all of
them even if the worker used the raw exit call. Process teardown recovers
unjoined storage. C++ destructors require normal runtime exit.

A worker exits with an opaque 64-bit join value in RDI and a separate
last-thread process status in RSI. Join returns status in RAX and the
value in RSI, including values whose high bit is set. A single joiner
or a successful detach owns collection. Detaching an exited worker
releases it immediately. A running detached worker releases its
reservation at exit. The final CPU assignment pins the thread payload
until the CPU leaves it. Both paths invalidate the public TID before
dropping process control for VM teardown.

By default RDX is zero and exit is unconditional. With
`thread_keep_last` the final live participant returns zero with its
address space intact. The CRT can run process finalizers there. Other
participants may release a last mapping at R10 with length R8 before
committing exit. A zero length skips this operation. Ordinary unmap
permissions and waiter cancellation apply. An unmap error returns to
the caller without publishing an exit. Creation and exit share the
address-space lock through the final count check and commit.

A thread may register one aligned ownership word in a writable shared
mapping. A [shared mutex](../../include/xc/shared_mutex.hpp) publishes
the address in the submission header before contending. Unlock clears the
word and wakes waiters before disarming. Exit checks the mapping and
existing resident frame, clears only a matching owner and wakes previous
waiters even if the owner died between clearing and waking. Keep the
mapping writable and live until disarmed. A protected operation still
needs its own recovery protocol. This contract supports one such guard at
a time per thread. Fork while armed returns `busy`.

Snapshot accepts private anonymous ranges. Fork copies the caller's context
and capabilities. The child sees empty queues and a new thread ID at the
same virtual addresses. Drain the caller's submissions, completions and reply credits
before forking. The root, manager, device holders and managed servers cannot
fork. An application can own one anonymous listener. After fork the same
handle in the child has only send rights and no badge. A parent can collect
its own child once, including after the child has
exited. Init receives separate birth and death notifications and retains
them for [manager recovery](services.md#replacing-the-manager). A parent
exit releases the collection obligation.

The C++ `fork_process` wrapper returns `busy` while the caller has a
[bound executor](#asynchronous-scopes). A child starts with a fresh
ring pair and cannot resume pending tickets. Outside a scope the wrapper
locks the process cleanup list, any linked [descriptor owner](descriptors.md#fork-and-page-retirement),
then each small-object class in ascending order. Both copies unwind in reverse. This
keeps the child from inheriting an internal lock owned by a missing thread.
Applications must arrange their own fork boundary for application locks,
constructors in flight and any libraries with mutable global state.
Sibling stacks and TLS remain in the child's address-space snapshot.
Only the caller has a live thread there. No sibling TLS destructor runs
in that child. Storage still referenced by the program can survive until
process teardown, including records private to absent threads and a page
detached from a sibling's allocation list just before the snapshot. Such
a page has no link to a live list in the child.

### Reading execution state

The clock address in `Initial` maps a single read-only physical page into
every process. `clock_ns()` reads elapsed monotonic time without entering
the kernel. A validated shared TSC uses the same origin and unsigned Q32
nanoseconds-per-tick scale on every CPU. The fallback reads a counter
published by CPU 0 every 5 ms. `clock_ms()` and the raw `clock` call
return the whole milliseconds of this same timeline. The clock survives
thread migration and fork. Scheduling and interrupt latency affect the actual wakeup time.

The native `sleep`, `wait_word` and `enter(wait)` calls take absolute
nanosecond deadlines. For single operations, `wait_word_for` and
`enter(wait_for)` take nanosecond durations. The kernel converts those
once before admission. Every queue stores an absolute deadline.
Zero yields for sleep and polls for the other two kinds of wait.
All ones means no deadline. An already expired nonzero deadline permits
a ready event or a word mismatch to win without queueing a new wait.
Expiry of an event wait does not withdraw its requests.

`EventLoop::call` and `request` accept an optional final `Deadline`.
An exclusive call requires idle rings and no older reply credits. It leaves
unrelated messages in the process inbox. The kernel rejects an expired
deadline before admission. After admission a timed-out wait leaves a
ticket, just like an ordinary wait. The exclusive wrapper owns that
ticket and cancels it, then consumes the single terminal event even when
a reply won the race. A timeout cannot undo an operation or revoke a
[delivered grant](capabilities.md#transfer-and-failure-boundaries).
Use a fresh transfer buffer if the peer could still write the old one.

Use `Deadline::after_ns(duration)` or `Deadline::at_ns(timestamp)` with
`sleep_until`, `wait_word_until` and `EventLoop::wait_until`. Carry one
deadline through retries. Positive durations on the coarse clock include
one interval of uncertainty, added only at construction. Overflow saturates
to infinity. `sleep_ns` takes a duration. `sleep_ms`, `wait_word`,
`EventLoop::wait` and `Deadline::after` retain millisecond durations.

Read the fixed online processor count through `cpu_count()` on the same
page. `cpu_statistics(i)` returns that CPU's switch and timer counters
through registers. These independent observations can advance between
calls. The aggregate `statistics()` samples the CPUs independently into
a fixed-size record. A busy sample can include objects created during
the scan or retired after their CPU was read. Process, thread, handle
and request balances are exact once the relevant operations are idle.
Reading the counters does not stop other processes.

The read-only completion page also holds a separate cache line with the
thread ID, current CPU and low affinity word. The kernel publishes changes on
migration and affinity updates. Each field is an independent observation.
A later migration can make a CPU observation stale immediately.

A logical CPU ID occupies 16 bits. Counts include the possibility of
65,536 CPUs. The current xAPIC adapter has a smaller physical address
space. CPU membership is fixed during a boot.

- `affinity_word(i)` samples CPUs 64i through 64i + 63 of the caller.
  `affinity()` reads word zero directly from the completion page.
  Words past the online set read as zero. A zero low word is valid when
  all eligible CPUs are higher. Samples can span a concurrent update.
- `affinity_word(i, tid)` and `affinity(tid)` return `Result<u64>`.
  A zero thread ID denotes the caller. A stale ID returns `Status::invalid`.
  A raw query passes the thread ID in RDI, zero in RSI and the word
  index in RDX.
  On return RAX holds the status and RSI holds the full mask on success.
  This preserves all 64 bits, including a mask of all ones.
- `set_affinity(mask, tid)` selects a nonempty low word and clears the
  others. `pin_cpu(cpu, tid)` selects one CPU anywhere in the set.
- `set_affinity_words(data, count, tid)` requires exactly
  `ceil(cpu_count() / 64)` words. The kernel stages the input before
  acquiring scheduling ownership. Empty masks, offline bits, bad input
  addresses and stale thread identities leave placement unchanged.
- `Thread::start` with the default mask and `fork_process` inherit the
  complete set at publication. `Thread::start_on` pins a new worker.

After TLS setup, the C++ library reads the clock and the caller's thread
ID, CPU and low affinity word without a system call. Higher words and
explicit thread IDs go through the kernel. The [native TCB](../../include/xc/tcb.hpp)
begins with the compiler's self pointer at FS:0, followed by the two
ring addresses. The runtime keeps one copy of those addresses. It uses
Clang segment-qualified loads at offsets derived from the prefix layout.
Call `thread_pointer()` only with a live TCB. Early runtime code can use
the raw `get_thread_pointer` operation and the
`clock`, `self`, `core` and `affinity` calls. The kernel retains authority
over scheduling and never trusts the application to supply its own state.

On x86-64, `Startup::fsgsbase` reports whether all online CPUs support
direct FS and GS access and xCore enabled it. Check that field before
using those instructions. A new thread begins with zeroed bases. A
forked thread inherits both live values. User code that borrows FS must
restore it before any C++ TLS access. The raw getter returns the live
thread pointer even if user code changed the base directly. The kernel
never follows this address or inspects a TCB field. Keep FS and GS
selectors unchanged. In MSR mode only `set_thread_pointer` changes the
saved pointer.

The [reserved pager records](../../include/xc/pager.hpp) identify a request,
mapping generation, byte offset and access. A future supply operation must
bind the response to that live request, consume it once and check the attached
memory capability against the requested and granted access. Replacement,
unmapping and process death must cancel obsolete requests. There is no active
user pager in this milestone.

### Constructing a process

Boot enters the [static root](boot.md#first-user-executable) directly.
For all later programs, a holder of launch authority passes one
[construction record](../../include/xc/launch.hpp) to `start`. The caller
supplies the first instruction address, stack size, an opaque label,
resource limits, endpoint and grants. A distinct reserve right permits
using the emergency memory budget. The caller keeps input buffers stable
until the call returns. The kernel captures and checks each descriptor
before applying it to an unpublished address space.

Each placement reserves a disjoint page range. Demand-zero pages have
no initial data. A byte source can begin at an offset within its range.
Private pages can borrow initialization bytes from a permanent immutable
view, including the boot payload. For another source the kernel captures
the initialized bytes directly into private frames. A shared mapping
requires transfer rights and sufficient object access. A private
snapshot can only attenuate the source's current permissions. The
destination's maximum access is the requested access in both cases.
A resident snapshot leaf uses the same access as a first fault into
the destination. Even a private page the parent can read may be
inaccessible in the child.

After placement, writes can patch writable private words. They cannot
modify a shared object. A seal permanently lowers maximum permissions.
The optional immutable view is an aligned subrange of the constructor's
view. The kernel chooses addresses for that view, the clock, entry page,
guarded stack and event rings. Binding and publication follow successful
entry validation and preparation of the first thread. Failure leaves
no new PID, handle, mapping or port binding. COW may leave a source PTE
read-only until its next private write. A non-executable entry returns
`invalid`. Failure to allocate the initial records or materialize an
executable entry returns `no_memory`. An unreadable context returns `fault`.

The [ELF builder](../../include/xc/elf/prepare.hpp) takes a byte view and
an interpreter resolver. It tries the lowest aligned bias for a movable
image, skipping the space occupied by its peer. A fixed program or
interpreter can sit at the user address ceiling. The builder emits segments and
prepares relative relocations and seals. Its [archive adapter](../../user/loader/archive.hpp)
selects files for the current boot package. Other constructors may submit
their own non-ELF plans. Run `xmake test system/construction` to boot a
different root and exercise the transaction independently of services.

### Executables and threads

The x86-64 profile uses little-endian ELF64. The image reader follows the
[gABI program headers](https://gabi.xinuos.com/elf/08-pheader.html) and
[dynamic table](https://gabi.xinuos.com/elf/08-dynamic.html). Load segments
may start mid-page. Their rounded page ranges must be disjoint, readable and
free of simultaneous write and execute permission. Entry must name file-backed
executable bytes. A library can omit the entry. The UEFI adapter has a
separate aligned high-half ET_EXEC profile.

The process entry receives a read-only startup mapping and queue pointers.
The kernel supplies the [system prefix](../../include/xc/abi.hpp) and copies
only the requested opaque context. The [launch request](../../include/xc/launch.hpp)
limits the synchronous copy to 64 KiB. Larger inputs use a separate mapped
object. Each destination page can have an independent physical frame.
A fault on any source page abandons the unpublished process. Fork copies
the same bytes at the same address and replaces the system prefix.

The [native record](../../include/xc/program.hpp) describes program
headers, entry, load bias, creation mask and PT_TLS. A command tail and
physical working directory follow as optional terminated strings, each
bounded to one page including its terminator. Empty arguments and the
root directory cost no extra bytes. Both the interpreter and CRT check
the total length, individual bounds, terminators and leading slash.
The CRT installs the directory and mask before module initializers run.
An inherited directory is a name snapshot. Its use still requires a file
grant and a successful search at the owner.

The initial root uses its own linker headers to bootstrap TLS and RELRO. The
interpreter receives a read-only boot archive and follows DT_NEEDED by file
name or absolute path under /boot. It passes a process-local link context in
RCX to the native CRT. RCX is zero for static programs. Each subsequent native
thread receives its argument and its own queue addresses in RDI, RSI and RDX.

The [dynamic linker](../../user/linker/) resolves eagerly. It supports SysV
and [GNU hash tables](https://maskray.me/blog/glibc-and-dt-gnu-hash), global
and weak definitions, unresolved weak references and executable-first lookup.
Supported x86-64 RELA operations include RELATIVE, 64, GLOB_DAT, JUMP_SLOT,
PC32, 32, 32S, SIZE64, DTPMOD64, DTPOFF64 and TPOFF64. RELR handles packed
relative offsets. Static PIE and the interpreter use only relative fixups.
The linker seals library segments and GNU_RELRO before entering program code.
Symbol versioning, IFUNC, COPY, text relocations and late loading are outside
the current profile.

The [CRT](../../user/runtime/runtime.cpp) uses x86-64 variant II
[TLS](https://uclibc.org/docs/tls.pdf). The initial [thread control block](../../user/runtime/tls.cpp)
owns its mapping. Workers build theirs in the storage supplied at entry.
Static TLS blocks precede the aligned thread pointer.
Module IDs start at one and include the main executable. The CRT installs
TLS before preinitializers, then runs initializers in dependency order.

### Returning from C++ code

Returning from the main function drains thread callbacks and then process
callbacks. Each [list](../../user/runtime/callbacks.cpp) selects the most
recent matching entry and frees its storage before invoking the function.
Application code runs outside the lock and can register other callbacks
or call `__cxa_finalize(dso)` recursively. Manual finalization leaves
registration open. Threads executing callbacks concurrently can finish
in any order. Join workers before returning from the main function.

The final empty check closes process registration under the process list
lock. A later `__cxa_atexit` reports failure. Both registration functions
also report allocation failure. Module finalizers run in reverse order.
The main thread drains any new TLS callbacks before clearing FS.base and
releasing its mapping from the stack. Worker return and `exit_thread`
drain callbacks and destroy the control block. Worker storage remains
reserved through kernel exit, so a worker can enter the exit call without
writing FS again. A direct process exit skips these steps.

The [allocator](../../user/runtime/heap.cpp) uses [page-sized slabs](../../user/runtime/slab.hpp)
for up to 1,008 bytes at ordinary alignment. Five independent size classes
own the partial pages. A free bit names one available stride, leaving
the first stride for the page header. The payload header names its class,
so even another thread can return it without touching the shared page
metadata before locking. The last return detaches the page and releases
the guard before unmapping. Larger or over-aligned requests own individual
mappings. See the [allocation study](../benchmarks/coordination/heap/README.md).
`allocate_bytes` returns null on failure. The [C++ operators](../../user/runtime/operators.cpp)
include sized and aligned forms. With exceptions disabled, a failed
allocating new exits with code 125. A bad load description uses code 126.

### Asynchronous scopes

The [executor](../../include/xc/async/executor.hpp) borrows one thread's
[EventLoop](../../include/xc/events.hpp). The caller owns both objects.
Give the executor exclusive use of the rings for the entire call. Other
threads can run independent executors. A CPU migration preserves the
binding. A nested run on this thread returns `busy`.

```cpp
xc::EventLoop loop;
xc::async::Executor exec(loop);
auto result = exec.run<1, 512>(
    [&] { return services::ping_async(exec, 42); },
    services::ClientEvents{}, xc::Deadline::after(1000));
```

The factory builds a lazy, move-only `Task<Result<T>>` after the thread
has entered the scope. Use the [client functions](../../user/client/async.hpp)
and [lifecycle handler](../../user/client/lifecycle.hpp) from user code.
The executor needs Clang's aligned coroutine allocation mode, enabled by
xmake. In this example one 512-byte slot on the native stack holds the
frame. The scope accepts 1–64 slots. Their size must be a multiple of 64
bytes. A frame that exceeds the stride or requires alignment above 64,
and a group that cannot acquire all its children, report `no_memory`.
There is no fallback allocator. An inactive thread keeps no arena.

Await a temporary or move a task into its single consumer. Use
`co_await async::join(left, right)` for both results. `Finish::first`
requests cancellation of the unfinished sibling. With `Finish::primary`
only the left completion can stop the other child. All three forms wait
for both terminal outcomes. The executor resumes ready tasks in FIFO
order on this thread. Never detach a frame, let it escape `run`, or hold
a lock or mutable service view while suspended. Use cooperative suspension
points for long-running work.

`co_await exec.exchange(port, packet, deadline)` borrows a message until
resumption. Keep any grant handle live through the exchange. A received
reply replaces the packet, including a fault reply with a nonzero status.
A local timeout leaves it unchanged. The caller may also sleep until an
absolute deadline. `stop()`, a scope deadline or an error from the event
handler cancels the scope. Cancellation stops waiting for a business
result. The executor can still take time to withdraw the request and
drain its completion. A peer may have committed an operation already.

Use an event handler for independent arrivals. It receives the event
and an owning handle for any attached grant. Move the handle to retain
it. A listener must also resolve or retain each incoming reply token.
`ClientEvents` is for clients without listeners. Dedicated servers can
use the [explicit service loop](../../user/services/service_loop.hpp).
See the [KVM comparison](../benchmarks/coordination/tasks/README.md)
for the cost of each approach.

## C++ results and error handling

All C++ targets build in C++26 mode. The native ELF targets use Clang's
bare-metal triple, disabled exceptions and RTTI, and header-only facilities
from LLVM libc++. The [freestanding configuration](../../include/xc/freestanding.hpp)
isolates the installed libc++ headers from the host threading backend.
No hosted C++ library or libc is linked into the kernel or guest.

[Result<T>](../../include/xc/result.hpp) is an alias for
`std::expected<T, Status>`. Use it for an operation that either returns a
value or fails with a typed cause. A function with a status alone may return
`Status` directly. Predicates can return `bool`. Null represents absence
in lookups. A negative integer error is part of the native syscall encoding.
Asynchronous events carry a separate status because even a failed completion
can contain useful data such as a fault address. Neither layout contains a
standard library object.

```cpp
auto region = xc::Mapping::allocate(2);
if (!region)
    return region.error();
auto *bytes = region->data();
bytes[0] = 42;
return xc::Status::ok;
```

Check the active alternative before dereferencing or reading the error.
The working draft marks [throwing value access](https://eel.is/c%2B%2Bdraft/expected.object.general)
as freestanding-deleted. Use non-throwing observers, `transform` or
`and_then` on the target. An unexpected error must propagate or be
handled at the current layer. Reserve kernel panics for violated internal
invariants or a fatal loss of the initial task.

## Bounded diagnostics

Use [checked formatting and output](diagnostics.md) for native diagnostics.
The kernel and the console share a bounded renderer. The panic path has
its own emergency output.

## Exclusive sparse memory

Use `create_storage(page_count)` for storage that one service maps
at a time. The length is a logical quota. Handles retain the object
across service replacement. The active owner must map the whole region
read-write. A second mapping fails with `busy`. The mapping cannot split,
change protection or enter a snapshot. Fork preserves the handle and
omits this exclusive mapping. Unmap or exit releases ownership only
after old translations and waiters retire.

- `populate_page(address)` installs backing and translation or reports
  failure. If page-table creation fails, newly allocated backing rolls back.
- `next_resident(address)` starts at the given page. A successful result
  is a mapped address. Missing radix branches skip whole empty subtrees.
  A miss does not allocate backing.
- `discard_page(address)` removes a translation, waits for retirement,
  releases the data and prunes empty radix nodes. Later reads see zeros.

All three operations use page-aligned addresses in the exclusive
mapping. The VM guard serializes page changes. Ordinary shared memory
retains its concurrent lookup and alias semantics.
