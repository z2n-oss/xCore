# CPU placement and address waits

## Order and decision rule

The [C3 comparison](../benchmarks/coordination/ownership/README.md) and
[placement study](../benchmarks/coordination/placement/README.md) are complete.
Keep their guests, drivers, source, rejected candidates and per-client tails.
The [address wait comparison](../benchmarks/coordination/waits/README.md)
selected per-owner wait directories and a shared red-black implementation. A change to a different subsystem
must have its own control. Keep polling, timer frequency, IPC admission
and the VM policy fixed while comparing indexes.

1. **Placement.** Count actual decisions and remote reads, fix singleton
   recognition, and compare one pass with idle hints. Keep ordinary
   placement simple if the opportunity is small.
2. **Address waits.** Measure collision, cancellation and storage costs.
   Compare indexes separately from synchronization, then validate the
   selected ownership protocol in the guest. Prioritize eliminating the
   per-process table and unrelated queue scans.
3. **Review.** Revisit other fixed indexes and scans. Close a comparison
   after a control, a credible challenger, an explanation of any repeated
   losses, a retest and independent validation. A new trial needs a new
   falsifiable explanation. Preserve a faster general solution when a
   simpler replacement causes material harm.

### Placement

At `fced1da` ordinary placement could read the same CPU's parking flag
and pressure in two passes. [Selection](../../kernel/sched/scheduler.cpp)
now checks the entire affinity for a singleton and tries a locally
eligible event peer. Remaining calls take a single pressure pass. Only
timer donation looks for a parked peer. [Measurements](../benchmarks/coordination/placement/README.md#choosing-among-many-cpus)
include the advisory mask, owner transition costs and high-ID tests.

- [x] In a [separate diagnostic kernel](../benchmarks/coordination/placement/README.md) count calls by reason, mask words
  and eligible CPUs examined, remote parking and pressure reads, early
  exits, repeated visits, idle transitions and post destinations. Relate
  the counts to scheduling events, assignments and time. Include timing
  of remote reads against local reads on a pinned host. Separate actual
  counters from estimates of cache traffic. Only report inter-node
  measurements on a host with independent NUMA nodes.
- [x] Check an exact singleton anywhere in the mask, including the
  highest bit, padding, a second bit in a later word, inheritance and
  replacement. Prefer existing integer bit primitives when the installed
  freestanding library cannot supply `std::countr_zero`. Skip zero words.
- [x] Compare the existing two scans with a single scan and early exit.
  Measure whether searching for a global minimum improves completion,
  balance or migrations enough to justify the reads. The assignment
  still needs a valid target under process ownership. A sampled load
  is only a hint.
- [x] Isolate a compact idle hint. Intersect `affinity[word] & idle[word]`
  before choosing a set bit. Keep the local parking flag, ordered post,
  final drain and wake obligation authoritative. A stale or missed hint
  can cost a placement opportunity. It must never suppress a required
  wake. Compare maintaining hints without reading them to using them.
  Have the owner update only on actual transitions. Measure extra RMWs,
  cache-line sharing, true contention, stale choices and cross-node
  traffic where observable. No write on every remote post.
- [x] Test idle, partly loaded, saturated and mixed runs, including
  sparse, dense and single-CPU affinity, high CPU IDs, different levels
  of sharing and simultaneous control changes. Preserve the [compact
  parking regression](../benchmarks/coordination/README.md#idle-notifications-and-cpu-ownership).
  That experiment coupled the bitmap to notification. It did not test
  an advisory intersection maintained only by the CPU owner.

A flat mask needs 48 bytes at 384 CPUs and 8 KiB over the entire 16-bit
index space. The representable range is separate from the boot adapter's
actual interrupt routing limit. A hierarchy or compressed set would
add lookup and update work for ordinary dense sets. Defer it until a
measured problem warrants the complexity.

[WakeTargets](../../kernel/sched/wakes.hpp) is a different object.
Each issuer owns a row of 16-byte words. Its storage in bytes is
`C × round_up(ceil(C / 64), 4) × 16` before page rounding. This is
16 KiB at 256 CPUs, 48 KiB at 384 and 256 KiB at 1,024. Flush work
scales with touched words. Review actual row occupancy, clearing, CPU
locality and memory cost against the [earlier comparisons](../benchmarks/coordination/capacity/wakes.md).
Keep the verified coalescing and delayed-issuer independence unless
another representation justifies replacing them.

### Waiting by object

The baseline at `1b30619` puts all waiters in 128
global locked chains. Hash collisions couple lookup, synchronization
and cancellation. Every process
pays for 128 heads and two active words, 1,040 bytes on x86-64, even
with no waiters. Adding buckets would amplify this coupling. A shared
wake can search and validate a prefix more than once. Preserve the
[older wake and poll results](../benchmarks/coordination/README.md#separating-yield-and-wake)
as controls for different mechanisms.

- [x] Measure empty, unique and contended keys, chain visits, repeat
  probes, blocking and failed claims, live memory and retained space
  after a peak. Account for both shared and private waits. Separate
  lookup, queue work and CPU dispatch.
- [x] Give each distinct key a FIFO. A private key belongs to an
  address space and uses the virtual byte offset so COW preserves it.
  A shared key belongs to the backing region and uses its byte offset.
  Pin or otherwise prove the owner's lifetime before following a queue
  through an alias. A recycled physical address cannot identify a new
  generation of an old object. Keep cancellation by mapping and thread
  independent of index size. Compare stable nodes embedded in waiters
  with separately owned queues, including first and last waiter cost.
- [x] Serialize comparison and registration against wake under the same
  key protection. Registration may not fail after publishing a link
  unless it removes every link. Timer, cancellation, unmap, process
  stop and wake compete for exactly one removal. Unlink before posting
  an assignment. Never block on a peer gate under an index lock. If
  protection is dropped, retain only stable identities and validate the
  live binding again. Define the visibility and final release point of
  a key and of the last mapping. A failed allocation must leave no
  published waiter or orphaned key.
- [x] Use direct links for arbitrary cancellation. Aim for constant
  work to append or detach on an existing FIFO and work proportional
  to deliveries for a batch. Distinguish the cost to find or remove
  the key from the cost of changing its queue. Measure the degenerate
  case of one key with many owners and alias mappings.
- [x] Test aliasing at different virtual addresses, a shared object
  mapped twice in one process, COW, remap of the same VA, stale timer
  entries, concurrent registration and delivery, timeout, cancellation,
  unmap, forced exit and recovery, allocation failure and high-water
  reclamation. Check no missed or duplicate completion, dangling link,
  unbalanced resource count or dependence on a stopped CPU.

### Comparing indexes

Use one operation trace and the same FIFO semantics, allocator
accounting and key equality. Measure against the current chains.
Shortlist at least one dynamic hash design and one balanced tree. A
segmented hash offers stable storage and local growth. Open addressing
reduces indirection but needs bounded clusters, deletion and growth.
Intrusive AVL and red-black trees offer bounded depth without a table
rehash. Compare available tuned implementations before writing another.
A radix index is competitive for shared prefixes. A B+ tree earns its
fanout when node occupancy offsets split cost and slack. A small sorted
array is attractive when shifts and a second representation pay for
themselves. Exclude unsuitable designs with a concrete reason before
implementation. There is no required winner.

Compare mean and worst-case work, locality, pointer reads, memory
per active key and empty owner, allocation and release, probe lengths,
rotations, rehashes, splits and peak retention. Include lookup, miss,
registration, arbitrary cancellation, wake-one, bulk wake and churn.
Check contention, per-client progress and code complexity separately.
At comparable performance prefer deterministic bounds and stable
tails. A clear hash win needs explicit collision, memory and growth
limits and evidence under independent distributions.

Use hosted tests for deterministic trace replay, failure injection,
concurrent owners and sanitizers. Use paired, pinned KVM boots with the
same ordinary guest, separate diagnostics and unchanged controls.
Cover small and large key populations, dense, sparse, skewed and
colliding keys, many threads on one address, disjoint processes,
cross-process shared memory, batches, deadlines and lifecycle churn.
Vary CPU count and placement. Repeat small work after growth. Include
p50, p95, p99, p99.9 and maximum where the sample population supports
them. Report the sample unit and count. Keep rates, actual work,
memory and fairness alongside tails. Hold back a distinct workload
before choosing the implementation. Compare the preceding release and
[historical best](../benchmarks/baselines.md). Attribute stable losses,
try a general repair and retest before accepting a trade-off.

### Related indexes

Check CPU masks in revocation and placement, per-process capability
banks, endpoint waiting and cancellation, IRQ routing, timer removal,
VM range indexes and frame allocation. For each, record the unit of
growth, owner, publication and retirement protocol, current hot scans
and consequences of collisions. Separate a bounded local operation
from a system-wide limit. A useful bound on one IPC submission, a
cache line or one allocation segment does not justify capping the
system at that size. Choose types, RAII and compile-time layout checks
that remove work and encode lifetimes without extra dispatch.

| Index | Growth and ownership | Current cost and follow-up |
| --- | --- | --- |
| [CPU masks](../../kernel/task/affinity.hpp) and [translation residency](../../kernel/vm/residency.cpp) | Flat words follow actual CPUs. An assignment owns its affinity. The address space publishes a revocation before checking reader acknowledgements. | A placement may read eligible CPUs. A shootdown may inspect empty words and fence remote readers. Keep these protocols separate. Count actual targets in C5. |
| [Handles](../../kernel/cap/handles.hpp) | Per-process segments own generations and vacant slots. Banks protect independent groups. The endpoint publishes an already reserved slot. Closing a grant transfers the last release out of the claim. | Aliasing a bank costs exclusion without extending key search. Audit full-group search and disconnect during C4. |
| [Endpoint](../../kernel/ipc/state.hpp) | Sender credits own the storage. The recipient owns active and unread lists. A reply or terminal event frees a credit after unlink. | A single target claim serializes fan-in. Unread and delivered requests need different order guarantees. Measure the lifetime of the target claim in C4. |
| [Virtual ranges](../../kernel/index/packed.hpp) | Each space owns an inline sorted prefix, then a tree with gap summaries. Translation retirement precedes release. | Local leaf shifts are bounded. Bulk changes still visit affected ranges. Keep range metadata outside the wait index. |
| [Frames](../../kernel/index/frame_bands.hpp) | Arena maps grow with available physical memory. Slabs remember the owning arena for remote return. | Last-reference drops and fallback arena probes can share cache lines. Check after bursts in C5. |
| [IRQs](../../kernel/device/devices.cpp) | Lines and port ranges follow hardware resources. The lease owns a binding and removal revokes it before reuse. | The controller serializes hardware programming. Audit delivery and the retry scan separately in C6. |
| [Timers](../../kernel/index/deadlines.hpp) | The scheduler lends each armed thread's node to one CPU. Removing a known node requires no system-wide search. | A remote completion still acquires the timer heap lock. Test expiry with migration and measure programming cost in C6. |

The shared [red-black implementation](../../kernel/index/rb_links.hpp)
is an example of using a small compile-time interface. Additional
parameters need an actual second caller. A container must not acquire
process gates, select a CPU or decide a resource limit.

### Wait comparison boundaries

Use `1b30619` for the chain code. Freeze input traces before linking
either alternative into the scheduler. First isolate the index on one
owner. Then use separate guest controls for a hot key, unrelated private
keys in one process, separate processes and shared mappings. Keep an
uneven staggered workload on odd CPU counts out of selection. Use the
same guest archive and host runner for competing kernels. Keep counters
out of timing images. Preserve the mixed messaging and grant checks
even if wait throughput improves.

Compare a dynamically growing linear-probe table with backward-shift
deletion and direct references to slots against an intrusive AVL with
parent links and early termination on unchanged height. Use identical
FIFO membership and direct cancellation. A second AVL uses independent
queue records to measure the cost of replacing the queue head against
another pointer and an allocation on first use. Keep a direct replay
of the original multiplicative hash, cancellation chains and walk. Test
uniform, skewed, sparse and clustered inputs and deliberately collide
each hash separately. A miss must check the complete key. No timing
threshold is a correctness test.

The VM red-black index maintains non-overlap, page gaps and neighboring
ranges. Word keys need none of those fields. The supervisor's AVL owns
its nodes and erases by search. Neither can transplant a live FIFO
head directly. A packed leaf adds a fixed per-owner reservation.
Page-sized B+ or radix nodes would have to amortize their slack over
many distinct live keys per owner, while address locality varies from
one shared offset to scattered virtual pages. Start with the two
smaller representations. Revisit segmentation if rehash dominates a
clear table win, or fanout if pointer reads dominate tree latency.

A private address space owns its private keys. An explicitly shared
region owns its offsets. One lock protects each such index and its
queues initially. Measure same-owner contention separately from
cross-owner interference. Participating operations can only try the
lock. A process writer may queue for it. Drop it before acquiring a
process, retain the original mapping across ordered handoffs and never
use a saved raw thread after unlocking. Keep the cancellation path
small for an idle process. Reuse active hooks instead of allocating a
per-process array. Record the final protocol in the SMP decision after
the comparison.

### Separating unrelated keys within an owner

The [one-lock control](../benchmarks/coordination/waits/README.md#one-lock-per-owner)
regressed both the multiple-controller and cross-process work.
Compare independent lock and tree roots within one owner. Size the
first allocation by metadata page and cache line. A local partition
can hold arbitrarily many keys. Do not replicate cancellation heads
per partition. Keep publication under a process or mapping pin. An
owner with no directory has no registered waits. Before returning zero,
order that observation against publishing the directory and rechecking
the user value. Prove that a timer can locate the same lock after an
early wake without borrowing a retired map. Measure activation, memory
retained by one key and by a drained owner, scan costs during unmap,
and the cost of contending on a compact active summary before keeping
one. Compare alternatives only for demonstrated costs.

### Isolating tree balance

The VM choice cannot settle the point-key case. Keep the same intrusive
parent links, exact key lookup, head replacement and FIFO splice.
Compare the VM red-black insertion and deletion repairs stripped of
gap propagation and range ordering against the height-based version.
Check parent links, red adjacency, equal black heights, root color and
FIFO order before timing. Compare both under one owner and partitioned
owners. Count index hits, first and last registrations, repeated keys,
rotations and repair work. A wait and its eventual wake can entail
both lookup and mutation. Do not infer a preference for AVL from a
presumed read ratio. Keep the unselected implementation out of the
release kernel.
