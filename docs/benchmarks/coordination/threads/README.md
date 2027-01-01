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
