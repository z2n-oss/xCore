# How xCore runs a command

After [signing in at the serial prompt](guide.md#set-up-a-local-account),
type `hello Alice`. This short path crosses most of the system.

1. The serial driver receives an interrupt event. It reads the UART and
   replies to the shell's outstanding input request.
2. The shell posts two requests. It asks the service manager to launch a
   foreground application and the serial driver to watch for Ctrl+C.
   Its control capabilities authorize both operations.
3. The manager finds `hello` in the boot archive, selects its grants
   and uses the [ELF library](../include/xc/elf/prepare.hpp) to describe
   an address space.
4. The kernel creates an address space, establishes the initial stack and
   message rings and schedules a user thread. The C++ runtime installs TLS,
   runs constructors and calls `app_main`.
5. The program sends its greeting to the serial service. When it exits, the
   kernel reclaims the process and delivers the exit to init. The
   manager consumes the exit from a [shared page](../user/protocol/custody.hpp)
   and completes the original launch request. The shell retires the watch
   and prints a new prompt.

[Native utilities](specs/coreutils.md) such as `ls`, `cat`, `cp` and
`id` take this same route. Each child receives the launcher's subject,
creation mask and current directory name. It talks directly to its
granted endpoints. The console keeps the operations that change its
own state or need control authority.

If Ctrl+C arrives first, the [foreground loop](../user/shell/foreground.hpp)
asks the manager to interrupt that job. The manager checks the shell
identity, [subject](specs/subjects.md) and job number, so a delayed
interrupt cannot reach the next job. The driver buffers ordinary
characters for the next prompt. The console can run with echo and
tmpfs stopped. Use `svc` to see which unit failed. An administrator
can use `svc start tmpfs` to bring the volatile file service back.

## Resource boundaries

> Everything is an object. Access requires authority. Names provide discovery. I/O is composable and asynchronous.

A name answers where to send a request. A capability determines what
the caller may do. An open description can survive a name change. Its
lease keeps the same resource alive even if another file takes that
name. Native clients can use an asynchronous operation directly. The
POSIX view adds a process-local descriptor and its flags. See the
[object model](adrs/0019-resources.md) and [implementation status](plans/resources.md)
for the responsibilities of each layer.

## Users and applications

The [multi-user design](adrs/0021-credentials.md) separates the subject
on whose behalf a request runs, the grants that bound its authority and
the namespace used to discover objects. UID zero has no implicit
kernel rights. On the [system disk](adrs/0023-root-volume.md) a private
account store supplies one serial login. The [identity service](specs/identity.md)
checks a password and publishes a fresh session record. The shell
consents to installation of that subject. Programs inherit it, including
the native C++ file tools. The [application plan](plans/users-and-shell.md)
also tracks probes for unmodified Bash and the C library.

The [recovery console](specs/services.md#recovery-console) starts as soon
as serial is ready. A failed mount or invalid account store can prevent
login without losing access to service status or the public boot files.
Only a fresh enrollment marker permits first setup. A diskless launch
has no account store and uses anonymous access to volatile files.

## Who owns what

The [design rule](adrs/0011-simplicity.md) is to remove work at the
ownership boundary first. A faster route through the system must obey
the same authority checks, ordering and lifetime rules as its fallback.
The [performance record](benchmarks/baselines.md) keeps the workloads
and trade-offs behind those decisions.

| Component | Responsibility | Source |
| --- | --- | --- |
| Firmware adapter | Read separate files or embedded sections, establish CPU state and hand off XCBP | [UEFI](../boot/uefi/main.cpp) |
| Microkernel | Address spaces, threads, preemption, interrupts, capabilities, IPC and initial ELF mappings | [Kernel](../kernel/) |
| Initial process | Root grants, stable ports, retained memory objects, process records and manager recovery | [init](../user/init/init.cpp) |
| Service manager | Application loading, service policy, delegated grants and foreground jobs | [manager](../user/supervisor/manager.cpp) |
| Serial service | COM1 register access, interrupt acknowledgement and terminal I/O | [serial](../user/services/serial/serial.cpp) |
| Volatile files | Read-only archive at `/boot` and sparse RAM tree at `/tmp` | [tmpfs](specs/tmpfs.md) |
| Persistent files | Root namespace, Unix metadata, open inodes and checkpoints | [ext2](specs/ext2.md) |
| Block driver | GPT validation, partition bounds, isolated device lease, split queue and completion interrupts | [virtio-blk](specs/block.md) |
| Identity service | Account and group records, password verification and session publication | [identity](specs/identity.md) |
| Native utilities | Files, copying, links, identity queries and text output | [Coreutils](../user/coreutils/) |
| Shell | Login prompts, command parsing, working directory and creation mask | [shell](../user/shell/shell.cpp) |
| Runtime | Symbol resolution, TLS, C++ lifetime and dynamic allocation | [linker](../user/linker/), [CRT](../user/runtime/), [runtime contract](specs/runtime.md#returning-from-c-code) |

The [wire definitions](../user/protocol/) describe messages and startup
slots. The [clients](../user/client/) turn those into typed operations.
For example, a file client borrows a capability from its startup record.
The manager can attach a replacement server to that port. Init keeps the
port alive through [manager replacement](specs/services.md#replacing-the-manager).

### From a name to a file

The [launcher](guide.md#build-and-run) refreshes the EFI System Partition
on one GPT disk. Firmware reads that FAT32 partition. The disk also has
an unused Microsoft Reserved Partition and an ext2 partition. After
handoff the user-space driver confines ordinary sector requests to the
validated ext2 extent. The [FAT32 service](specs/fat32.md) has its own
disposable test environment.

For `cat /home/alice/notes` the [client](../user/client/files_path.hpp)
selects the root service port. For `cat /boot/welcome.txt` it selects
the volatile service port. Each owner checks the path. It can resolve
the caller's subject against a read-only session mapping without a
round trip to the issuer. A name grants no access to the underlying
sectors. Only the volume owner can submit requests to the block driver.
The driver stages sectors in its [translated DMA window](specs/pci.md).
The kernel controls the window and interrupt source. It never parses
filenames, inodes or sector requests.

The owner checks an open lease for subsequent file I/O. An open grant
can outlive unlink, replacement or logout. Revocation prevents new
session-authorized lookups, including those from children that still
carry the old subject. The [descriptor contract](specs/descriptors.md)
explains shared positions and reclamation.

### Inside a process

A [process slot](../kernel/task/process.hpp) owns an address space, handle
table, [endpoint](../kernel/ipc/endpoint.hpp) and [device state](../kernel/device/device.hpp).
A [thread slot](../kernel/task/thread.hpp) holds the saved machine state,
one wait and one pair of message rings. A process links its live threads
through their embedded membership nodes. CPU ownership of registers or a
pending transfer pins the corresponding thread.

The endpoint borrows links from [request credits](../kernel/ipc/state.hpp)
owned by senders. A single ordered list holds accepted requests. Its
unread suffix awaits delivery. The process gate protects changes to the
endpoint. Teardown detaches waiters, disconnects callers and releases
handles. Retired memory is drained after releasing the relevant claims.
The endpoint and hardware state must be empty before the process slot
is reused.

## When a service disappears

As an administrator, run `crash tmpfs`. The file service receives a
control request and takes an invalid-instruction fault. The kernel stops
the process, detaches its endpoint and completes pending calls with a
peer-disconnected status. Init records the exit. The manager binds the
original port to a new process endpoint and grants the replacement a
handle to the original memory object. The client can then submit a fresh
request. The [service lifecycle](specs/services.md) defines readiness,
retry limits, manual control and job scheduling. The [device capabilities](adrs/0009-device-authority.md)
assign the driver its I/O range and interrupt without naming the UART in the kernel.

The [volatile store](specs/tmpfs.md) publishes a staged update in
sparse memory. A failure after publication but before a reply can leave a
completed operation whose caller never received confirmation. Check the
result before repeating an append.

The ext2 owner keeps its live lease records in a separate retained
object. It checkpoints the disk on `sync` and orderly shutdown. A crash
during an edit can leave a dirty volume. On the next mount the owner
can expose it read-only or refuse attachment. A read-only root prevents
new logins. Use `df` and `svc status identity` to distinguish volume
state from login availability. Recovery requires [offline inspection](guide.md#save-a-file-across-reboots).

## How the terminal keeps responding

The [serial service](../user/services/serial/serial.cpp) owns a queue for 16 writes.
Each event can hand at most 64 bytes to the device. The driver checks
whether the FIFO is enabled and uses the [QEMU UART's FIFO size](https://github.com/qemu/qemu/blob/master/include/hw/char/serial.h).
If output stalls, the driver arms a transmit interrupt and returns to its
event loop. It acknowledges a write after handing off the last byte. A full
queue reports busy. Two seconds without progress time out the remaining
writes, which may already have produced partial output.

A restarted shell can replace a pending reader. Input stays buffered until
the reply succeeds. On an interrupt the driver disables both sources,
services the device and acknowledges the route before reenabling the
sources it still needs. See [QEMU's interrupt handling](https://github.com/qemu/qemu/blob/master/hw/char/serial.c)
and the [hosted FIFO tests](../tests/host/serial.cpp).

## When two threads run together

The [trap dispatcher](../kernel/sched/trap.cpp) directs a system call,
fault or interrupt to its handler. [Placement](../kernel/sched/scheduler.cpp)
chooses the next runnable thread. A [machine return](../kernel/sched/context.cpp)
restores the selected context and notifies peers after the guards are gone.
The [IPC handoff](../kernel/sched/handoff.cpp) can reuse an assignment on
the same CPU. The [timer](../kernel/sched/timer.cpp) and [address wait](../kernel/sched/words.cpp)
code share the same runnable-slot publication step.

Each CPU owns a ready queue, a deadline heap and a current thread.
Runnable siblings can alternate without taking a shared lock. If a
syscall grows this CPU's ready queue and would resume the same caller,
the next waiting thread gets a turn. A busy service can therefore
wake a local client without making it wait for the next timer. To move
a thread, the owner saves its registers and posts the thread to the
other CPU. A busy CPU can share work with an idle peer when affinity
permits. A timed wait puts a node into the local heap. A reply from
another CPU removes the node before waking the thread. Expiry checks
the TID and timer owner again before acting.

The [clock](specs/runtime.md#reading-execution-state) measures time in
nanoseconds. The 5 ms slice bounds a CPU-bound thread's turn. A shorter
deadline can interrupt that turn. With a stable KVM clock, an idle CPU
can stop its timer until the next local deadline or incoming work.

[IPC entry](adrs/0006-async-rings.md) freezes the submitted prefix and
wait policy once. Requests extend admission to the current port owner.
Uniform replies use the origin thread in the token to identify the
client. Both directions claim the server before the client. For several peers, the caller can claim each
involved mailbox once. Both local and ordered delivery use the same
frozen data and recheck authority before committing. A waiting peer
receives the completed batch directly. A busy server drains accepted
requests from its mailbox later.

A [process gate](../kernel/task/identity.hpp) belongs to a stable directory
cell. A CPU can use a handle bank or a wait lane while a sibling uses a
different one. Delivery claims the endpoint. Stop, migration and join
take exclusive control of the affected process. Operations on several
processes reserve their gates together and check identities again.
Gate acquisition never closes admission to the machine or scans CPUs.
Placing an unpinned thread may still read the load of every eligible CPU.
The [earlier review](kernel-review.md) explains why the common queue
limited progress. [ADR-0005](adrs/0005-smp-transitions.md#coordination)
gives the current lock order and the cost of conflicts.

A stop or affinity change posts a control request to the CPU holding
the assignment. That CPU coalesces duplicate requests and handles a
bounded batch. The last departing CPU releases the address space.
Init learns about births and exits from embedded records.
A busy receiver can delay notification without delaying retirement
of the address space.

Statistics sample CPU-owned counters. The sampler reads all removals
before additions so a cross-CPU completion cannot appear without its
corresponding acceptance. Each field can advance independently during
collection. Shutdown reads published records without stopping admission.

Each address space has its own VM lock. Faults and snapshots in different
processes can overlap. Submitting requests from an existing thread's
rings needs no VM lock.

The process's [handle table](../kernel/cap/handles.hpp) starts with one
page of banks. A CPU starts in its preferred bank and can use another.
Additional pages grow on demand. Any CPU can look up or close a handle
directly. The bank protects a slot until the caller takes its own
reference or copies the metadata.

A CPU can keep the same address space across a short call and while
briefly polling for a reply. While queued for its own VM lock it continues
to handle invalidations. It drops the old root before waiting on a different
address space. A writer sends requests to CPUs that still hold its root.
They can discard a few cached translations and keep running. The writer
edits its interval index while they work. It reuses an old frame only after
each peer has acknowledged or switched away. See the
[SMP](adrs/0005-smp-transitions.md) and [memory](adrs/0007-memory.md) decisions.

## How messages move

The [event loop](../include/xc/events.hpp) owns a writable submission ring
and a read-only completion ring. Each holds 16 entries. A client can submit a
batch, do other work and match `event.ticket()` to the `Ticket` returned
by `post`. Application cookies may repeat. `pending_submission` tells the
owner whether the entry is still local. A client can also use a
blocking convenience function when it has no other work in flight.
`request` waits only for that reply. It returns `busy` if an earlier
request, submission or unread completion is still outstanding. Other
arrivals stay in the inbox. For multiple operations, create one
`Deadline::after(milliseconds)` or `Deadline::after_ns(nanoseconds)` and
pass it to `wait_until` on each
iteration. An expired deadline still permits a ready event.

Use `cancel(ticket)` on the originating thread. Once cancellation succeeds,
still reap the response. A local withdrawal needs a flush or wait. An
accepted request already owns the required completion credit. If a reply
or disconnect won the race, cancellation returns `missing` and leaves the
original response intact. A delivered grant remains with the recipient.

The kernel validates the handle, copies the request and reserves a completion
credit. A server receives a single-use reply token. A full queue reports
backpressure. A timeout ends the wait and leaves admitted work outstanding.
When a receiver is already waiting, a request can go directly into its
completion page. Otherwise the sender supplies a stable slot in the
service inbox. The [launch budget](specs/runtime.md#resource-policy)
sets the queued request limit. Its default is 128. A server can
queue replies with `post_reply`, then submit them with the next `flush` or
kernel wait. Only rejected replies return events to the server.
The [service loop](../user/services/service_loop.hpp) drains a full submission
prefix and retries once. If there is still no space, it replies directly
to the one unqueued token. A revoked token ends that client's operation.
Discarding such an event preserves the original wait deadline. Readiness,
shell self-restart, shutdown and input delivery use immediate acknowledgements
because later actions depend on their ordering or outcome.
A client can attach a shared memory handle with reduced rights. The
receiver gets a new handle when the request reaches its completion ring.
The mailbox keeps a private reservation until that point. Closing the source
after submission leaves accepted grants alive. If a batch cannot be
accepted together, each entry gets its usual result. The `ipc_grants`
counter in `stats` counts handles delivered or queued through the local
batch path. Each service has a [wire contract](../user/protocol/).
The [client library](../user/client/) reads the grants assigned by the manager.
File and management clients check reply lengths and advancing cursors
before returning directory entries, tasks or service state.
The native file tools use the same file messages as other clients and
have no view of the private tmpfs tree.

A process can call `create_channel()` and then `fork_process()`. The
creator receives requests. Its child keeps a send-only handle. Closing the
listener disconnects outstanding calls. Anonymous channels and managed
service ports share page-backed storage. Try `channels` for same-CPU pairs,
`channels cross` for a ring of cross-CPU pairs or `channels cancel` to see
a worker hand off one request and exit with unread requests.

## Limits of this baseline

The initial system targets QEMU q35, x86-64 and UEFI. It uses 4 KiB
pages and a 5 ms scheduling quantum. On the default KVM platform
[one-shot alarms](specs/runtime.md#reading-execution-state) also honor
shorter deadlines. [XCBP](specs/boot.md) places the startup
objects below 4 GiB and describes usable RAM across a 126.5 TiB direct
window. Process, thread, handle and device storage grows on demand.
A [launch budget](specs/runtime.md#resource-policy) can limit the
resources a single process can use. Directory metadata preserves
generations even after payloads are released.

Init budgets up to half the free pages at first allocation for
[tmpfs](specs/tmpfs.md). Metadata and resident blocks share the budget.
Sparse holes consume no data pages. A separate sparse budget holds
disk leases. The [session projection](specs/subjects.md#session-projection)
retains its records until reboot. Exhausting its budget prevents new logins.

The manager can crash without stopping healthy services. Losing init or
taking a fatal kernel exception stops the system. Tolerating arbitrary
checkpoint corruption, repairing dirty filesystems automatically and running
existing POSIX binaries are outside the
current [scope](specs/xcore.md).
