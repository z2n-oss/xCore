# Thread creation, migration and retirement

## What each measurement includes

Use the [pinned KVM comparison](README.md#measuring-unrelated-interference)
at two, four and eight CPUs. Keep the release archive, CPU map, guest
arguments and host drivers constant within a series. Each timed boot has
one warmup and nine samples. Lock profiles run three invocations without
mixing instrumented results into the latency series.

| Workload | Timed interval | Correctness checks |
| --- | --- | --- |
| `sysbench threadlife` | One creator pinned to CPU 0, a local worker and 256 complete lifetimes. A separate set of probes measures time until the creator observes user entry. | The worker checks its TLS pointer and CPU. The join result identifies the same worker. |
| `sysbench thread_remote` | The same controller with the worker pinned to the last CPU. | Both timestamps for the entry probe are on the creator. |
| `lifegroup` | Each CPU runs a different process creating, running and joining a local worker 256 times. A controller on CPU 0 releases the workers and waits for the last lane. | Require a distinct ID on reuse, successful joins, progress on every lane and resource return. |
| `dispatch transfer` | Two workers per CPU. Each performs 256 round trips to the next CPU and home. | Each leg checks the requested affinity and both the kernel CPU number and the ring header. A TLS marker must survive the trip. |
| `dispatch` | Two pinned workers per CPU hand off by yielding. | Exact turn, thread identity and completed handoff count. |
| `dispatch move` | Untimed stress. Includes deadline expiry, migration, unpinning and load balancing. | Affinity, TLS, progress, expiry and final process resources. |
| `retire` | Untimed stress or lock profile. | Old thread IDs, timed waits, reply ownership, stop during final exit and resource return. |
| `interference` | Independent request channels beside repeated worker creation and retirement. | Record worker completions separately from RPC rates and latency. |

### Concurrent lifetimes

The [controller](../../../user/bench/sched/lifegroup.cpp) forks once per
CPU and keeps its original CPU. A shared memory object contains a barrier,
separate cache lines for the lane totals and a contiguous slice of latency
samples for each worker. Fork, initial startup, eight warmup lifetimes per
lane, sorting and process teardown are outside the measured interval.
The controller reads the guest TSC before releasing all lanes and again
on the same CPU after the last lane arrives. The slowest lane reports
its own interval. A lane increments its progress count only when it has
completed a join and has yet to observe the first finish. A low minimum
can indicate an imbalance even if total throughput looks good.

Take the resource snapshots at matching barriers with all child processes
alive. Free pages, live threads, processes, handles, memory objects and
requests in flight must agree. After the timed barrier each child verifies
that a second join fails and that the last worker's stack, TLS and two
ring addresses no longer name mapped pages. The shell compares resource
counts again after all children exit. These probes cover the last mappings
and repeated reuse. The public interface cannot enumerate the kernel's
entire free-slot bitmap.

### Migration

The [round-trip measurement](../../../user/bench/sched/dispatch.cpp)
includes two affinity changes and two independent CPU queries. The
starting and ending samples are on the home CPU. It deliberately includes
time waiting to be scheduled on a competing destination. Keep this
separate from the cost of two FS writes and from same-root rotation.
The controller also times the full parallel interval. At eight CPUs the
run includes 4,096 round trips and 8,192 completed migrations.
