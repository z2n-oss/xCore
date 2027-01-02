# Sparse handle tables and retirement

[Capability semantics](../../../specs/capabilities.md) require a stale
name to remain stale in the child. An empty segment can carry 128
different generation numbers. Fork now packs those numbers into a
private metadata pool with seven records per page. Live segments,
partially disabled segments and exhausted slots keep their exact
representation. Lookup rejects a name whose directory leaf is absent.

An ordered grower uses a saved record only after the resident free
lists run out. It publishes a fully initialized page to bank readers.
Allocation failure returns `no_memory` and leaves the record intact.
This moves some allocation risk from fork to later growth. The parent
keeps its pages for immediate reuse, including under memory pressure.
A live process pays no new shared writes or cross-bank synchronization
when it closes its last handle in a segment. The table grows by 16 bytes.
The process stays at 3,904 bytes in this build.

Final release runs after the last CPU assignment has left and process
control has drained participants, or on a private failed draft. With no
remaining readers it can drop the objects and retire the namespace as a
unit. One local accounting update replaces per-slot updates. Ordinary
close still locks the slot's bank. Both paths release the same object
references, including the full identity of a device lease.

## Host comparison

[Results](host.csv) use the IPC contract fixture and real handle, IPC,
device and region code. The control is `c45e23c`. These measurements
isolate the handle portion of fork and exit. They exclude VM cloning,
guest scheduling and application startup. Bytes measure child metadata.
Groups count the 16-slot groups visited during a complete child walk.

| Peak → live | Child bytes before → selected | Groups | Copy and retain, µs | Release references, µs |
| --- | --- | --- | --- | --- |
| 16 → 11 | 4,096 → 4,096 | 8 → 8 | 0.272 → 0.160 | 0.294 → 0.109 |
| 65,536 → 65,535 | 2,101,248 → 2,101,248 | 4,096 → 4,096 | 1,369 → 1,223 | 1,497 → 554 |
| 65,536 → 11 | 2,101,248 → 303,104 | 4,096 → 8 | 880 → 52.8 | 4.86 → 0.675 |
| 21,507 → 131 shuffled | 696,320 → 425,984 | 1,352 → 728 | 273 → 145 | 3.87 → 1.51 |
| 65,793 → 513 spread | 2,121,728 → 2,117,632 | 4,120 → 4,104 | 888 → 794 | 15.6 → 6.76 |

The last two shapes test independent distributions. One live handle
per segment eliminates nearly all space savings. Fork and final
release still inspect the directory up to the historical peak. Point
lookup follows one key. A 16-slot availability query across all eight
banks visited 8, 1, 16, 8 and 9 groups respectively, reconstructed
from allocation and close order. Each visited group contributes at
least one slot.

The columns isolate batch retirement, direct group visitation and
accounting, then one-pass snapshot construction, then compact history.
The first compact version increased high-index port creation and close
by about 3.5% on dense, shuffled and spread tables. Inspection showed
two radix walks per close and redundant clearing before root copy.
Reusing the pinned slot page and constructing the root directly brought
all three cycles within 0.5% of the control. The selected build still
traded about 7 µs of sparse copy time against the fastest compact trial.
The isolated results do not establish a cause for that variation.

Four simultaneous readers of one handle queued 65,443 times in 65,536
bank acquisitions. Four readers using separate banks queued zero times.
The [earlier KVM transfer profiles](../integration/README.md) also
recorded zero queued handle locks. Keep bank placement unchanged. The
dense exit profile removed 1,638,375 acquisitions across 25 teardowns.

## Method and checks

- Build with Clang 23.1.7, C++26, `-O2`, pthreads and LLD. Run on
  host CPUs 2–5. Use one retained region, issue grants round-robin and
  close from the back to the target population. For shuffled input use
  `std::shuffle` with `std::mt19937(7821)`. For spread input keep every
  128th grant. Count physical metadata pages in the host frame backend.
- Report medians of four runs with increasing and decreasing build order.
  The first retirement ablation was measured in the initial series.
  Lock counts come from separate `XCORE_LOCK_PROFILE` runs. Timed samples
  batch 127 guarded lookups or space queries, 31 memory creation and
  close pairs, 13 detached port creation and close pairs, or 32 reads
  per worker. Large copy, release and reset samples time one operation.
  P99 is the nearest rank within each run. For 25 samples it is the
  maximum and only a rough indication of tail cost.
- Run `xmake test ipc-contracts/ipc`. A second fork with gaps verifies
  old names, exact generations and failure rollback. A reader checks a
  stale name during restoration under its bank guard. Release, ASan with
  leak detection, UBSan and TSan passed, as did formatting and clang-tidy
  on the changed translation units.
