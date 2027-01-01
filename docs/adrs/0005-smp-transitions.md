# ADR-0005 — Separate address-space work from scheduling

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

[xCore](../specs/xcore.md) requires parallel execution and safe reclamation.
A CPU waiting for a lock with interrupts masked cannot process a revocation
interrupt from the owner. Waiting with the old root active can deadlock.

## Decision

A scheduled thread belongs to exactly one CPU. Its state is in registers,
in the owner's private FIFO or in a published transfer to that CPU.
The assignment pins the process until the owner saves the old state and
transfers or drops the slot. A local yield or
preemption can choose the next thread without acquiring shared state.
Siblings can keep their current root and I/O map. A change to a device
lease forces all residents to reload that map.

Keep the [CPU array](../../kernel/sched/cpu.hpp) private. Other CPUs can
publish a complete assignment, request a recheck or sample counters.
Only the owner selects a thread. Its current slot pins the selection while
the [return path](../../kernel/sched/context.hpp) drops guards, notifies
peers and waits for the destination VM lock if needed. A return carries
one frame or live ID and an action. Resuming live registers after eviction
requires the root and I/O map. Switching threads also restores the FPU
and FS base. An idle CPU has no current assignment.

On return from a syscall, compare the local FIFO length with its
length at entry. If it grew and the continuation still targets the
original trap frame, offer a FIFO turn after dropping all guards.
A blocked or replaced caller has already made a scheduling decision.
A saved frame points into its pinned thread. Only the uninterrupted
call returns to the trap stack. Check the continuation kind before
inspecting the frame so a poll ID cannot masquerade as a frame.
Use the same root transition after local rotation and after blocking.
This rule does not poll remote inboxes on register-only calls. Delayed
posts still rely on admission, interrupts or a later scheduling point.

A sender transfers its assignment through a [single-consumer inbox](../../kernel/index/local.hpp).
A successful compare and exchange links the fully initialized thread.
Producers never dereference the head they observed. Only the destination
CPU detaches a batch, completes its forward links in publication order
and appends it to the FIFO. A thread reuses one pair of links for
waiting, transfer and the runnable queue. Control requests have their
own links. A destination lock covers only posting, removal and withdrawal
of these links. A post requires the assignment's process gate. The CPU
pops before taking that gate and withdraws a racing repost before ending
an assignment. It processes at most the initial backlog, then rechecks
the selected thread if more requests arrived. Ineligible FIFO heads can
still require further selection. No fixed trap time is promised.

A sender publishes the thread before checking the idle
flag in the destination CPU's cache line. A busy target needs no write.
A parked target needs one successful clear and one wake. Every owner,
including one leaving ordered control, marks itself idle before its last
drain and control check. Use sequential consistency for publication, the
idle check and change, and the final drain. If the sender observes busy
before that park, the final drain must observe its work or a previous
drain has already consumed it. A clear after that park either cancelled
idle at the owner or incurred a wake obligation. The issuing CPU records
each obligation in its own [wake set](../../kernel/sched/wakes.hpp) while
interrupts remain masked. It links only the nonempty words. Duplicate
targets share one bit until the flush after dropping all claims, before
polling, resuming or halting. A committed wait that discovers a control change leaves
admission before handling that change. It never repeats the operation.
A CPU without local work after a handoff can poll briefly before parking.
The poll retains only residency. It holds no thread, admission flag or
lock, services translation requests and leaves the root before halting,
waiting on control state or entering a different root. A post for the
same root can reuse its translations and I/O bitmap.

IPC and address waits prepare a successful return before handing the
assignment to another CPU. A successful waker detaches and posts the
waiter without writing its saved frame. Cancellation and timeout still
override the result before publication. The state needed to unlink a
wait and choose the destination fits in the first cache line.

A poll starts after saving the full user state. A blocking address
wait puts the non-recycled thread ID in the poll continuation before
releasing the assignment. An IPC wait and a control retry use zero to
require ordinary restoration. Each outgoing register save
also records its CPU. The kernel uses only general-purpose registers
during an uninterrupted poll. With the same resident root and no pending
control change, the incoming owner may reuse FS and the FPU when both
the non-recycled ID and the last save CPU match. Another CPU running
that thread would have to save it again before publication. A recycled
slot would have a different ID. No pointer to the old thread is needed.
Every real switch restores the incoming thread pointer. Select one mode
for all CPUs before launch. With FSGSBASE, the running thread can
change both user bases. Sample both registers at save and fork. A live
getter reads the hardware directly. Trap entry has already exchanged
GS, so access the user value within a pair of SWAPGS instructions
surrounding a single register-only instruction. Interrupts stay masked
and the non-maskable trap halts without accessing CPU-local GS. No
other kernel operation may run with user GS active. With the MSR
fallback, the kernel records the pointer on an explicit change and
restores that record on a real switch. No hardware read is required
at save. See the [paired measurements](../benchmarks/coordination/thread.md).

A stopping process
drains any remaining pollers outside process control before releasing
devices or page tables.
A busy CPU can donate one eligible thread at the next timer tick.

Each CPU owns its count of accepted assignments. Local creation and
admission of a remote post add one. A departure removes one. Rotation
and direct local replacement leave the count unchanged. For placement
only, estimate another CPU's load by adding its published count and
pending posts in a widened sum. A concurrent admission
may be counted twice or missed. No lifetime decision uses this hint.
Check for a singleton across all affinity words. After the local event
peer check, stop at the first zero pressure or take the lowest observed
pressure. Timer donation checks parking separately. Only publication,
the local park handshake and the wake set can discharge a wake obligation.
See the [placement comparison](../benchmarks/coordination/placement/README.md#choosing-among-many-cpus).

A running thread can change its own affinity word under a local
process pin. The pin excludes foreign mask changes and stop. If a
control request is pending, the ordered path withdraws it before a
move. Mask validation and publication to the read-only thread view
are common to both paths. Save all register state before posting the
existing assignment. The former CPU keeps no thread pointer across
the post. Drop the pin before dispatch or the existing empty-queue
poll. A migration passes no live-register identity. A whole-set write
from user memory still stages and validates all words before commit.
See the [paired migration study](../benchmarks/coordination/placement/README.md#removing-process-wide-serialization-from-self-migration).

Each CPU owns an intrusive [deadline heap](../../kernel/index/deadlines.hpp).
A timed wait lends it a node embedded in the thread. Only the local CPU
can arm the node. Publish the wait reason and owner in a single atomic
word. A remote wake removes the node before publishing a new assignment.
The heap lock is a leaf under the endpoint or word claim. Expiry copies
the complete TID and releases the heap before looking up any owner.
Acquire admission and the wait claim, then check the binding and timer
owner again.

Separate the monotonic timeline from CPU-local event delivery. On q35
the [KVM clock probe](../../kernel/arch/x86_64/kvm_clock.hpp) temporarily
borrows the tail of the startup page, one CPU at a time. Unregister the
page before publishing that CPU online. Check the actual stability flag,
version, rate and common epoch on every CPU. Only then publish one
immutable Q32 conversion in the read-only user clock page. A running VM
must retain this TSC domain. Live host migration is outside the platform
contract. With no validated source, CPU 0 publishes periodic time.

Sleep, event and word waits carry absolute nanosecond deadlines. Only
the timer owner programs its local APIC. Choose the earlier of the heap
minimum and the end of a 5 ms scheduling slice. Use TSC deadline mode
when supported, otherwise count down a calibrated interval. Recheck
time at delivery, including for a stale alarm after remote cancellation.
An idle CPU without work, retries or a deadline needs no recurring
interrupt on the stable clock. The [clock comparison](../benchmarks/coordination/time/README.md)
separates time reading, alarm programming and preemption.

Sleep and event expiry claim the waiter's endpoint. Recheck the wait
in case an early wake or a reply won. Word expiry also requires the
matching lane. Consume at most eight deadlines per admission.
Changed affinity or a conflicting wait can take the ordered path.
[The timer experiment](../benchmarks/README.md#local-deadlines) compares
these policies under CPU load.

### Task identity and lifetime

Give processes and threads their own [segmented directories](../../kernel/task/registry.hpp).
A slot retains its generation and admission identity for the life of
the system. The [payload](../../kernel/task/storage.hpp) owns a separate
frame only while the object exists. Lookup follows a bounded number of
radix digits. Vacancy groups link only non-full segments. A writer
increments the generation on reservation and retires an exhausted slot.
Growing the directory never relocates an old gate. This costs permanent
metadata proportional to the peak number of simultaneous bindings.
A segment uses as many cells as fit beside its vacancy word and link.
The radix tree indexes whole segments. The final vacancy mask excludes
unrepresentable names, including the reserved zero in the low word.

A PID lookup takes the gate of the selected cell. An IPC participant
or timer may read a stable gate address before admission. It must hold
coverage and validate the published binding again before reading the
payload. A closing process removes the port binding and thread owners
before releasing their payloads. The [launch and inherited limits](../specs/runtime.md#resource-policy)
are separate from allocation. The VM lock serializes creation with a
policy reduction across temporary writer releases.

The parent links only direct children. Its gate protects both ends of a
child-wait link. The child also needs its own gate to change its parent
or publish a zombie. The supervisor consumes a FIFO of embedded birth
and exit records. Producers post immutable records to its inbox. They
try to notify the consumer without waiting. On conflict the posting CPU
retries at a tick. A directory reference and an exit record reference
keep the process alive until the last observer lets go. The supervisor
can see a short-lived fork after its parent has already collected it. A zombie has no user
mappings or thread payloads. It keeps its own record until the parent
waits or departs and the supervisor has received the exit. Either
consumer can go first. Neither exit nor delivery allocates a queue node.

Keep the assignment bit on the thread. Once admission closes for a stop,
count outstanding assignments in the cancellation walk. Count an exiting
thread even if it has already saved its exit code but still owns a CPU.
Only the last departure can reclaim the process. Joining an exited
thread withdraws its published owner before removing the stack mapping.
If the joining thread was already waiting, the exiting CPU performs that
removal while still assigned. Mark the exit as retiring and keep it on
the member list through the CPU's final departure. A concurrent stop
must still count this obligation. Release the queue page and thread
payload before returning the slot to the vacancy index. A running process incurs
no write to a shared reference count on a block or wake.

### Coordination

Each permanent [process cell](../../kernel/task/identity.hpp) has its own
writer queue and endpoint claim. Writers exclude other writers, endpoint
operations and local operations on that binding. Independent processes
can publish, stop and retire at the same time. The directory protects
only reservation and return. A vacancy word transfers a slot. A directory
lock covers growth and transitions of extended groups to or from full.

A CPU running a thread can use a striped reader count in the process
payload. Its assignment pins the storage. Multiple CPUs may use the same
stripe. A handle bank or wait lane still protects the actual edit.
The endpoint claim can coexist with these local readers. The gate keeps
that claim addressable even when the payload is absent. Check writer
intent before publishing a reader, then check again after publishing.
The first check prevents a succession of refusals from keeping a writer
busy. The second handles a ticket issued between the first check and
publication. A writer takes a ticket before looking for readers.
Sequential consistency on these steps prevents both sides from seeing
the other as absent. Release of a claim or decrement of a count publishes
the completed work.

[Control transactions](../../kernel/task/lock.hpp) need at most one caller
and one peer per submission. Discover stable keys under caller protection.
Try to reserve the set without waiting. On collision drop the prefix and
join the busy FIFO alone. If a second owner is also busy, release the
reservation and queue in increasing stable address order. In this last
case an earlier participant can queue behind another participant.
Ordered reservations prevent a cycle. No user of the payload may begin
until the entire set is reserved and earlier readers have left. Readers
never wait for a writer. Waiting CPUs service TLB requests. No unrelated
gate participates in the transaction.

A change of scope can invalidate every borrowed pointer. Reread links
once after dropping the caller, then check coverage, generation and
authority at the point of use. Reject a further replacement without
chasing a stale token. Split larger teardowns into withdrawals. Keep a
port unpublished but reserved until the old mailbox is empty. Drop all
claims before private VM work. Reacquire only the owner protected across
the suspension and revalidate other bindings on demand.

Begin request admission with the caller. Resolve the port, extend to
its destination and recheck the binding before accessing peer state.
A uniform reply has a [token naming the origin thread](0006-async-rings.md).
Read the published origin owner and claim the server then the client.
Recheck that the directory still selects a covered process.
Neither direction needs a record of the previous client.
For a request a local reader protects lookup until both endpoints are claimed.
A mixed prefix can extend this set once per distinct peer. Every
extension and claim must succeed before the first delivery.
Each claim covers the mailbox, the list of receivers,
reply credits and blocked receivers. A local
exchange can transfer one assignment directly. A cross-CPU exchange posts
a complete slot to its owner, who can run it immediately. Order the saved
registers, credits and deadline removal before publication. If allowed
by affinity, a service can stay with its client when there is no backlog.
A failed attempt reuses the frozen ring
prefix for general delivery. A [single limit](../benchmarks/coordination/simplification.md)
bounds refusals and conflicting claims together. Service TLB requests
between attempts. Persistent contention enters process control.

A per-process VM lock protects address ranges, page-table edits and
re-entry. A caller needing both locks takes the VM lock first. A thread
can queue for its active root's VM lock while servicing invalidations and
dropping residency on eviction. The dispatcher can try a different VM
lock once. On failure it leaves the old root and releases scheduling
state before waiting.

Divide each [handle table](../../kernel/cap/handles.hpp) into cache-line aligned
banks. Each bank lists its non-full groups. Prefer the local CPU's bank
for memory objects. A relaxed full hint can skip a bank. Only a writer
that has drained admission can confirm exhaustion, append another page
of groups or report a quota refusal. A published group never moves. The
first page includes the locks. Additional pages use a radix directory
whose height follows the segment number. Lookup takes a bounded number
of digits even after a process has held many more grants than it still
owns. A process retains the pages and generation history until reset.

An unsigned slot and a positive generation name one process-wide capability.
Keep the sign bit for hidden reservations, reject it on input and retire
exhausted slots permanently. Fork copies live slots, generation history
and vacancy maps into a private child while the parent is covered.
A shared slab pool with per-CPU arenas owns ports. The last handle
returns its slot even if the listener detached long ago.

Allocate a region before taking a bank lock. Queue for one bank before
trying local admission. If the owner is closed, drop the bank before joining
the process queue. An admitted CPU never waits for another bank. A read
can pin the object with just its bank lock. Mapping drops that lock before
entering the address space. Removal hides the slot before releasing the
reference. Reclaim the last reference outside both admission and the bank.
An ordered writer can wait for one bank because a bank holder cannot wait
for scheduling ownership or another CPU.

Charge handle additions and removals to the executing CPU. Sample all
removals before additions. The totals are exact after work settles. Region lifetimes extend outside admission,
so charge both ends to the object's immutable slab owner. Each arena count
stays nonnegative and their sum is exact at rest. See the
[bank comparisons](../benchmarks/README.md#memory-handles-and-grants).

A thread already owns its resident submission pages. Entering the kernel
to route a batch requires no VM lock. A CPU waiting for shared scheduling
state without the VM lock polls for translation revocation with interrupts
masked. It can leave the old root without either lock.

### Word waits

Each private address space and each shared region owns a
[wait directory](../../kernel/index/word_domain.hpp). The key within
the owner is a private virtual address or a shared byte offset. COW
preserves the first. Aliases agree on the second. Unrelated owners
never share queue locks.

An inactive directory occupies one pointer. The first matching wait
publishes a page of independent cache-line lanes with a compare and
exchange. The page remains stable until its owner dies. A lane has one
ticket lock and a [tree of FIFO heads](../../kernel/index/word_queues.hpp).
A hash selects a lock. The complete key selects the FIFO. Tree size
follows distinct live keys. The [same balancing code](../../kernel/index/rb_links.hpp)
maintains VM intervals with gap summaries. Wait heads need only links
and color. Inserting a duplicate or replacing a head cannot allocate.

Process admission orders a store to the user word before a wake can
observe a missing directory. Directory publication precedes the final
comparison under the lane lock. Thus a registration that misses the
store has already made its lane discoverable. Allocation failure cannot
leave a linked thread. Publish the lane, shared flag, reason and timer
owner together. Only the issuer can install a new timer on its CPU.
A timer claims the route and tries the recorded lane, then rechecks the
owner. Shared wakeups require each target's route, including a target
in the caller. The route protects a timeout's access to the shared
owner. Pin that owner until the lane lock has been released. A process
writer alone suffices for private queues.

A [shared wake](../../kernel/sched/words.hpp) verifies ownership of
the requested prefix before modifying any local state. On fallback
keep the caller's VM locked. An ordered writer may dispatch a covered
prefix. Drop the lane before blocking for the caller and a target
gate. Recheck the head and matching process identities after acquiring
the lane again. Keep the initial shared arrival serial as an inclusive
cutoff. A replacement or rearm cannot prolong selection. Reject serial
exhaustion before insertion. Unlink a prefix with one tree update.
Read the next link and clear each waiter before handing it off.

Revoke access before checking for address cancellation. A retiring
mapping holds its shared object through cancellation. Under the process
writer visit nonempty private lanes and use lower bounds on the virtual
range. For shared memory intersect the affected mappings with the range,
translate to region offsets and also check each waiter's process and
original VA. Another alias in the same queue may still be live.
Cancellation visits those aliases, even if they belong to another
process. There is no per-process mirror of the index. An individual
timeout or stop uses the thread's own links.

Each CPU can remember four readable page translations. Cache only a
positive lookup completed under the VM guard. Check the process ID,
address and revision while resident. A retry which serviced an interrupt
must revalidate. A writer advances the revision before publishing an
invalidation or draining the root, even if the last reader already left.
A saturated revision disables the cache. A hit in progress may finish
before a revocation, since it cannot acknowledge or leave until after its
last access. Only check for waiters after retiring old translations. Keep
removed shared objects alive through this check and cancellation.

For a nonzero wait on a cached private address, an otherwise idle CPU
can check the value up to sixteen times before taking a claim. The early
result is always a value mismatch. Successful blocking still requires
the final comparison under the lane lock. See the
[handoff experiments](../benchmarks/README.md#address-waits).

### Translation lifetime

The VM lock excludes new residents and serializes writers. A CPU records
its departure only after changing CR3. A writer updates the PTEs, publishes
one [command](../../kernel/vm/tlb.hpp) with release ordering and sends an
interrupt to the other residents. Each root has an inline 64-CPU word.
Allocate additional residency and acknowledgement words as needed before
publishing the root. The words are stable until the last resident leaves.
Each recipient acquires its bit before consuming the shared range.

Both wakeups and invalidations send words with a CPU base. Use a physical
destination for one recipient. A subset can use flat logical delivery if
every processor has a distinct hardware bit. Larger machines use the
discovered physical IDs. Use all-excluding-self only when one word covers
every peer. The xAPIC adapter rejects the broadcast ID and processors
requiring x2APIC. See the [Intel system programming
guide, section 12.6.2.2](https://cdrdv2-public.intel.com/835754/253668-sdm-vol-3a.pdf#page=415)
and the [KVM target sweep](../benchmarks/README.md#interrupt-destinations). Each peer acquires the command,
invalidates its translations and clears its own bit with release ordering.
A peer can instead leave the root. A late interrupt consults the current
root and the current command. It carries no pointer into a retired tree.

Invalidate up to four pages individually on this target. Reload CR3 for
larger runs and when unlinking paging structures. See the
[range measurements](../benchmarks/README.md#translation-invalidation).
The writer overlaps the wait with interval updates. Count actual detached
references. They fit on the stack for any contiguous span of 64 leaves
and up to six ancestors, or for much larger sparse ranges. On the first
overflow, drain the resident CPUs once under the VM lock before returning
a single reference. The same lock excludes reentry for the remaining
walk. Return full allocator words and carry the suffix into the next
batch. See the [retirement study](../benchmarks/coordination/retirement/README.md).
Untouched reservations have no reader translations to retire.
Device lease changes and failed table construction also drain residency.
An unmap pins detached shared objects through wait cancellation so
no outstanding waiter can refer to a recycled region.

The retirement object owns a fixed frame batch. Its destructor finishes
remote invalidation before the batch can drop a reference. Once residency
is drained or the root is already private to destruction, full batches
can return immediately. Count each private mapping as a distinct reference.
A retain borrows a live owner's reference. An acquire load of one while
surrendering that exclusive reference permits a plain atomic store of
zero. Concurrent owners use an atomic decrement. Only a zero count can
reach the free bitmap. A single-arena batch takes one lock. Mixed batches
group by owner, holding only one lock at a time. See the
[return trials](../benchmarks/README.md#returning-physical-frames).

A snapshot shares frames and clears write permission in both views, then
retires stale write permissions before returning. A scope-bound sharing
batch covers the span of actual downgrades, including partial failure.
An already protected source needs no invalidation. Permission changes
still validate every interval before skipping a redundant edit. See the
[unchanged translation measurements](../benchmarks/README.md#unchanged-translations). A concurrent writer that
misses in the TLB waits for the VM lock. A store through a still-writable
old translation precedes the last acknowledgment. A fault which replaces a
COW frame first removes the old translation, waits for readers, then makes
the new frame writable. The ordering prevents old readers from missing a
store to the new frame.

The current RAM-only runtime does not consume accessed or dirty bits.
Populate the accessed bit on present entries and the dirty bit on writable
leaves. Revisit this choice before implementing paging or writeback.

## Alternatives

A single transition lock simplifies ordering but serializes unrelated page
faults. A central eligible-thread index still shared one cache line across
simultaneous yields. Locking individual page-table nodes would need a separate protocol
for range edits, COW and safe node reclamation.

## Consequences

Independent snapshots and faults can overlap. Threads editing the same
address space serialize. A lock holder cannot sleep. Keep CPU-state, stale
translation, wait cancellation and resource tests alongside the
[scaling benchmark](../benchmarks/README.md#parallel-snapshots).
