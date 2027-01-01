# Native thread state and lifetime

## Reading the thread prefix

The [CRT](../../../../user/runtime/tls.cpp) installs a self pointer and
the thread's SQ and CQ addresses in a [user-owned prefix](../../../../include/xc/tcb.hpp).
The compiler places module TLS at negative offsets. The kernel sees
only a base register. It never accesses this prefix. A raw base query
remains available to startup code. The ordinary C++ getter reads FS:0.
No reserved slots, cache of the current CPU or executor state are needed.

Use the normal pinned release procedure. [Build IDs](prefix-builds.csv)
identify four archives with kernel `c879fd7cbecf`. The starting archive
is the accepted C6 image. First switch the getter alone. Then move the
two pointers out of module TLS and compare loading them via the self
pointer with Clang's `__seg_fs` qualifier. Offsets come from C++ layout.
In `llvm-objdump -d` the installed `sysbench` loads the SQ at FS:8 and
the CQ at FS:16. The thread ID view loads only the latter followed by
the ID field. No helper call remains.

[24 KVM boots](prefix/tls.csv) measured 512 batches per iteration on
2/4/8 CPUs. At two CPUs the median 64-getter batch fell from 10,432 to
169 TSC ticks, near the opaque call control. The thread ID batch took
214 ticks initially, 132 via the self pointer and 116 via direct offsets.
The CQ-only medians for the last two were 116 and 118 ticks. Use direct
offsets to remove a dependent load when reading thread state. The
three CPU counts agree on the direction of the ID change.

[Isolated call measurements](views.csv) include the timer bracket.
The original optimized ID loop took only 60 ticks for 4,096 reads.
Inspection showed a hoisted load. Discard those loop results. Place a
compiler memory barrier at each iteration, as in `tls`. Three runs after
warmup per boot in 18 replacement boots gave 6,679 / 2,973 / 2,937
ticks for 4,096 ID reads on four CPUs (`unfold`, `prefix`, `offset`).
Empty-poll p50 stayed at 194 ticks for all three. Each isolated raw
base query still took 192 ticks including the timer bracket. Only
`sysbench` changed among the 43 archive entries. Its corrected image
matches the final prefix build byte for byte.

[Local and cross-CPU channels](services/channels.csv),
[shared receiver](services/workers.csv), [mixed service](services/streams.csv)
and [interference](services/interference.csv) comparisons used another
90 boots. Direct offsets changed channel rates by +2.2/+4.6/+0.4%
and mixed elapsed time by approximately 0/+0.8/−1.2% against the paired
C6 control. The four-CPU mixed elapsed time remains 8.0% above the
earlier best. Eight-CPU shared receivers lost 6.0% overall,
with a loss in each pair. The self-pointer alternative lost
6.6% there too. Preserve these observations for the thread lifetime
comparison. Avoid a second ring representation. Neither alternative
supports claiming a general service-speed gain.

## Worker storage and reclamation

The user linker fixes the TLS graph before the first worker can start.
The CRT can pass just its [storage requirements](../../../specs/runtime.md)
at creation. The kernel reserves demand-zero storage next to the lower
guard, the stack, the upper guard and two ring pages. A join can then
retire all six intervals together. The CRT still owns template offsets,
the TCB, callback order and FS. The initial thread still needs its own
allocation. Kernel `Thread` remains 2,048 bytes, with its FPU area at byte
304. Only the cold end gains an eight-byte reservation address.

The [setup series](setup.csv) separates three decisions in 48 boots on
two and eight CPUs. The first comparison takes only the combined
reservation. The next omits a redundant clear before the worker's exit
syscall. The last sets FS with WRFSBASE when available. On two CPUs,
median local create/run/join time fell 12.0%, 14.0% and 16.3% respectively
from the separate mapping. On eight CPUs, parallel lifetimes per billion
TSC ticks rose 12.3%, 13.9% and 16.1%. Six masked boots exercised the
setter syscall. The `native` archive adds the SMP regression check to
`direct`. All the other archive entries and the kernel matched.

The follow-up used 36 release boots and [12 diagnostic boots](setup-locks.csv).
The original 256 local cycles and the combined ones each populated 1,024
pages including the rings. The working set did not grow. In the eight-CPU
parallel trial frame lock acquisitions fell from 70,531 to 64,194. No
application-side allocation or unmap call is needed on a worker. Storage
is still covered by the thread charge until collection. This shifts one
more interval to the joiner. Local join p99 rose by 4.1/4.7/2.5% on
2/4/8 CPUs in both boot orders despite lower total latency.

### Removing a run of mappings

The inline [range index](../../../../kernel/index/packed.hpp) located
and shifted the same suffix once per removed interval. The selected
`span` implementation locates both ends and moves the suffix once.
An indexed tree performs its usual individual erasures. Both forms
preserve the chain for cancellation and deferred release, so the VM
can splice the detached run without rebuilding a list. Protection,
split rollback and translation retirement keep their original ordering.
The host fixture removes a middle run split at both ends, reuses the gap
and erases the whole range with 8 and 192 initial intervals.

The 90-boot series compares `separate`, `native` and `span` using
the same workloads. [Local join p99](runs/threadlife.csv) now fell
3.3/3.4/3.1% against separate storage and total elapsed fell
16.2/17.6/17.3%. [Remote elapsed](runs/thread_remote.csv) fell
6.1/5.5/6.4%. [Concurrent throughput](runs/lifegroup.csv) rose
20.4/19.0/16.7%. Against the earlier Walk checkpoint the increases
were 19.2/17.6/16.4%. Two and four CPUs remain within 0.2% of the
fastest reference, and eight CPUs improved another 2.9%.

[Sparse retirement p99](runs/holes.csv) fell 2.2/8.6/1.6%. The
[single untouched mapping](runs/unchanged.csv) cost 1.2/2.0/2.0%
more at the median. Its eight-CPU p99 rose 31.6%. The two individual
boot medians were 636 and 838 ticks, against 614 and 602. On a second
placement the p99 difference was 2.8%. A single interval has no suffix
work to amortize. Keep a shared implementation with a known one-entry
extent for that case.

### Separating startup from steady-state traffic

[Build IDs](setup-builds.csv) cover every series. The [service samples](load.csv)
include an earlier clock control, the previous TCB and the new reservation.
`mixed` used 72 boots, `isolate` added a controller with no thread churn in
64 boots, and `other` used 60 boots with CPUs 10,8,6,4,2,0,11,9. Four-CPU
interference p99 first rose 75% from `clock` to `native`, then fell 20%
when repeated. The eight-CPU shared receiver lost 4.7% against `clock`
with `span`, then 8.4% on the alternative placement. These are real
costs in those samples. The churn-free control also reversed direction
as placement changed.

A final 60 release and six [diagnostic boots](receiver-locks.csv) held
the kernel fixed and requested zero worker storage in `loose`. This
restores the old mapping responsibility without changing the FS or
index implementation. The hot receiver loop starts after worker creation
and stops before joins. Its per-event operations do not create mappings.
On eight CPUs the separate allocation lost 3.5% against T3 while the
combined reservation gained 2.4%. Neither consistently predicts which
service run wins. The instrumented shared receiver still queued
14,902 of 32,173 process acquisitions with `span` and 15,332 of 32,615
with `loose`. Four-CPU solo throughput lost 10.9% against T3 even with
no worker churn. Eight-CPU mixed service elapsed rose 0.7%. The fixed
kernel comparison rules out charging all this variation to creating
and retiring workers. It does not establish a steady-state IPC speedup.

Independent [D](outside/holdout_d.csv), [E](outside/holdout_e.csv)
and [F](outside/holdout_f.csv) traces used 36 boots on 4/6/8 CPUs.
Rates changed by −5.0% to +2.0%, aggregate p99 by −4.6% to +7.6%.
On eight CPUs the slowest lane's p99 rose 17.7% for E and fell 12.4%
for F. Keep the losses in the ledger. Do not add placement heuristics,
special cases for one area or a second reservation strategy. Stop the
thread comparison here and recheck mixed traffic at integration.

Release SMP, volume, loader and population passed on `native` and
`span`. The latter matched the measured kernel and archive. The host
ownership and IPC contracts passed ASan with UBSan, leak checks and
TSan. The SMP check covers invalid lengths and alignment, protected
storage, raw termination, missing mappings after join and exact free
page return. Normal workers retain the original alignment, zero-fill,
migration, ring identity and destructor checks.
