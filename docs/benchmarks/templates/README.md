# Template and ownership review

These host checks isolate A1 and A2 from the other
[foundations work](../../plans/foundations.md). They compare the release
kernel at `c45e23c` with four cumulative changes. The
[build records](build.csv) identify every binary. Keep the earlier
[capacity measurements](../coordination/capacity/README.md) and
[performance baselines](../baselines.md) for comparison. Host nanoseconds
below measure algorithms, including replays of guest traces. They do
not measure guest syscall latency or contention.

## Generated code and build cost

Clang 23.1.7 compiled all 28 C++ translation units with xmake's x86-64
release flags, including `-mgeneral-regs-only`. Replaying those commands
with `-ftime-trace-granularity=0`, `-ftime-trace` and `-fstack-usage`
gave the same disassembly and relocations as the ordinary objects.
Count Clang events and distinct detail strings separately. Count text
symbols with `llvm-nm -CS --size-sort` on the C++ objects and match their
demangled names in the linked ELF. An inlined body can disappear from
the symbol list while its code remains in a caller.

| Measurement | Base | A1 + A2 |
| --- | ---: | ---: |
| Class instantiations / distinct spellings | 3,494 / 581 | 3,308 / 546 |
| Function instantiations / distinct spellings | 4,821 / 1,117 | 4,296 / 1,012 |
| C++ text symbols in objects / linked | 400 / 342 | 395 / 333 |
| Linked text bytes | 159,092 | 156,356 |
| Read-only data bytes | 6,970 | 6,970 |
| Largest individual static frame, bytes | 712 | 712 |
| Median compiler CPU seconds | 3.869 | 3.910 |

Four pairs of uninstrumented, sequential builds alternated order on host
CPU 9 (Intel family 6, model 186). Summed compile wall times overlap at
3.878–3.946 and 3.852–3.985 seconds. There is no evidence of a faster
build. Individual frame sizes exclude callees. `PendingBatch::enter`
grew from 120 to 248 bytes and `abandon` fell from 312 to 296 as their
separate 200-byte gather helpers inlined. The largest named pool or
arena frame fell from 104 to 40 bytes.

## A1

- **Gate sets.** A guard owns its gate set and exposes a borrowed,
  read-only view. A common insertion operation records each distinct
  gate in order. Stop testing coverage once a missing gate is known,
  while still collecting the complete plan. Two short typed scans keep
  access to the caller's links inline. Re-read once after dropping
  ownership, then validate each item at commit.
- **Task identity.** Each registry cell determines the object type and
  page geometry. Keep the embedded vacancies, extension pages and
  transition to an empty page under the existing ownership protocol.
  A scalar word shares the atomic reservation rules. The stale-object
  check shares its predicate without hiding the typed directory lookup.
- **Slabs.** Typed pools own construction, destruction, alignment and
  the frame source. An arena owns page links and occupancy. Private
  spaces rely on the owner's lock. Per-CPU pools lock only the metadata.
  Seven payload variants need three growth bodies. A returned slot
  precedes the first unused one, so an exhausted list can link one
  untouched slot from the live count. Discard a speculative fresh page
  after leaving the lock when another thread returned a slot.

[Gate and slab timings](objects.csv) report median nanoseconds per
transaction and median p99 of batch averages across six alternating
pairs on CPU 9. Gather used 257 batches of 256 transactions after 12
warmups. Each transaction started with an empty guard. Inputs used
MT19937 seed `0x46f9` and sampled destinations with replacement.
One peer took 43.09 and 43.15 ns. A full submission queue to one peer
fell from 83.21 to 53.22 ns. A full queue scattered over as many gates
as entries fell from 563.89 to 490.06 ns. The independent seven-item,
three-peer case fell from 73.71 to 70.21 ns.

The pool test used zeroed host pages, checked both ends of every
payload and timed 257 batches of 192 allocations and returns after 16
warmups. It varied a single pinned peer, empty turnover and bursts
of 192 or seven. A separate frontier counter raised private pinned
reuse from 2.17 to 2.67 ns. Eager linking recovered reuse but the
24-byte empty case still took 82.76 ns. The selected lazy link takes
54.47 ns there and preserves 2.17 ns reuse. A private full burst has
a higher batch p99 (7.23 to 8.10 ns) despite lower median cost.

[Growth and validation timings](growth.csv) combine four alternating
pairs of eight rounds of `growth-bench` for each input. Checksums and
directory pages matched. Zero tail fields mean that the operation
has no batch distribution. Outlining the entire stale lookup saved
608 text bytes but slowed thread retirement from 28.98 to 32.93 ns
at 24 live after 2,048. Isolating atomic words, storage, both changes
and direct page alignment gave 29.3, 32.8, 33.1 and 30.0 ns against
29.1 ns. Direct alignment coupled identity to allocation. Keeping the
lookup visible brought the repeat to 29.28 and 29.41 ns. Small thread
growth took 115.54 and 103.67 ns. At 65,664 live processes the resolve
median decreased slightly but its batch p99 rose from 51.17 to
55.67 ns. The unchanged lookup path warrants watching in larger
integration runs.

## A2

Ordered range operations borrow intrusive links. A red-black index
contains the order and balancing policy. A packed index owns the
inline entries and tree. The capacity bounds storage and validates a
full tree at compile time. One recursive builder operates on a cursor
and count. Validate a promoted successor once and carry it into
insertion. A failed edit at the exact promotion threshold leaves
links and representation intact. This costs 80 linked text bytes
over the preceding slab change and keeps promotion allocation-free.

[Replay results](index.csv) use the same timed driver and 127-entry
packed index for both versions. Each of four alternating pairs per
recorded four- and eight-vCPU trace used nine samples. Synthetic inputs
used seeds `18001 + 17 * pair + trace_cpus`, starting at pair one.
Positive pair counts indicate more time. Counts omit ties at 0.1%
resolution. Operation counts and peak storage matched.

An initial duplicate validation raised the 16-entry build by 5.45%.
Restoring direct inline insertion left 0.60%. Shuffling link order
changed the sign of the 128-entry lookup difference even with
identical search instructions. The fixed driver measured +0.40%.
Remaining costs include +2.05% for the 128-entry build and +2.20% for
the eight-vCPU boot trace. The 1,024-entry build measured −7.75% and
combined traces measured −1.45% and +0.40%. Keep the shared semantics
without padding or workload-specific code placement.

## Other boundaries and checks

- Coroutine frames share a heterogeneous ready queue. A typed promise
  extends the common frame and preserves the exact result. A binding's
  slot count and size describe actual storage. The execution context
  keeps scalar state separate. Typed resource deleters and scope guards
  retain their direct calls.
- Supervisor instances extend a durable row with transient readiness
  and notification data. Revisit composition at the next recovery
  layout change. The service event adapter adds operations to the
  native loop and the serial driver uses static hardware and test
  backends. Neither needs a runtime dispatch table.
- Manifest and image tools use concrete operations. The many index
  trial types and measured wrappers stay in host-only code.
- Release IPC, quiescence, registry, growth, ownership and index
  checks passed. The five contract and index checks also passed
  AddressSanitizer with leak detection, UndefinedBehaviorSanitizer
  and a separate ThreadSanitizer run. The tests cover gate ordering,
  stale IDs, pressure, failed allocation, a concurrent slot return
  during growth, range queries and failed edits before promotion.
  Formatting and targeted clang-tidy checks passed.
