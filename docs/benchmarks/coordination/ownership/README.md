# Independent task owners

The [last single-writer control](../capacity/README.md#separating-slot-order-from-image-layout)
is `3815470`. Keep slot reservation, publishing a runnable assignment
and its final retirement separate when attributing costs.

## Directory contention

[Host samples](slots.csv) report medians across workload shapes after
taking the median of five trials per shape. A pair reserves a slot and
returns it. The original index assumes an external exclusive writer.
It is safe only in the single-worker comparison. The ticket variant
protects each directory independently. The atomic variant claims a
vacant bit with compare and exchange. The first segment is direct.
Extended groups can change the nonempty list only under the directory
lock, when claiming the last bit or returning to an empty group.

With one worker the median rate fell from 53.0 to 47.4 million pairs/s
against the ticket. With eight workers it rose from 2.63 to 11.52.
The median sampled p99 grew from 3.41 to 4.19 µs at eight. Separating
the cell array from the bitmap and using a separate bit-claim path
each helped some cases. Neither held an advantage across workloads.
An extra active flag for 32-bit groups improved last-slot churn but
doubled the number of words and slowed the ordinary extended case.
Retry pauses also lost at four and eight workers.

The separate validation crossed 24- and 32-byte cells with three
populations and batch sizes on 3, 6 and 8 workers. The atomic word won
rate and sampled p99 in all 18 cases. At eight workers it delivered
12.27 vs 2.44 million pairs/s, with a 2.35 vs 3.64 µs p99. The slowest
worker took 1.65 times as long as the fastest, compared with 1.00 for
the ticket. This design trades FIFO allocation order for throughput.
It provides no per-worker fairness guarantee. Check guest progress and
tails after removing the outer writer. The directory never borrows a
task payload or protects an IPC transaction.

## Removing the common writer

The first ten studies in [trials.csv](trials.csv) and
[profiles.csv](profiles.csv) cover 1,110 KVM boots, including independent
diagnostic boots. Use the [kernel and patch hashes](images.csv) to
distinguish the prototypes. All used the same guest programs. Timings
are medians across nine measured iterations per boot after warmup.
Each latency is the median of the run percentiles, in guest TSC ticks.
The host has six physical cores with two logical CPUs per core. The
usual pin order is `0 2 4 6 8 10 1 3`. Each pair reverses launch order.
The diagnostic kernel counts boot and setup too. Writer wait time ends
when a ticket reaches the front. Reader drain time is part of the hold.

| Study | What changed |
| --- | --- |
| screen | `before` is P0.6. `leaves` adds independent device, registry, wake and CPU control ownership. `owners` replaces the common writer with a ticket and reader count in each gate. |
| striped | `rotation` queues on a conflicting gate. `lanes` separates the running callers' reader counters by CPU within each process. |
| single | `direct` claims the endpoint with the process ticket itself. |
| endpoints | `claim` separates endpoint ownership from writer intent. `line` isolates each stable cell on a cache line. |
| direction | `server` and `ordered` restore server-first acquisition over `claim` and `line`. A local reader protects the sender during port lookup. |
| diagnostic | `reserve2` reserves the gate set before draining any readers. Discovery rechecks links once after dropping the caller. |
| physical, smt, uneven | `bounded` processes at most the backlog at the start of a CPU control pass. |
| fifo | `fifo` joins the busy writer queue to prevent starvation. A second conflict takes tickets in increasing address order. |

In the striped comparison at eight CPUs, the shared reader word drove
sibling handle time from 2.45M to 11.79M ticks and word-wake p99 from
1,249 to 4,735. Spreading the counters reduced these to 2.53M and 1,630.
A 512-byte block in each live process separates the counters by a cache
line. Multiple CPUs can enter the same stripe. The writer checks only
the counters of the selected process. This removes the CPU-count scan
and shifts a bounded amount of work to writers.

Direct ticket acquisition also excludes independent local operations.
Two endpoints claimed in opposite order can both fail. The two-CPU
contention profile recorded 14,107 process acquisitions and 12,808 failed
process claims with caller-first `line`. With server-first `reserve2` it
recorded 953 and zero. These counts include different amounts of
work in the fallback. A separate endpoint claim allows handle and word
operations to overlap IPC. The cache-line boundary costs permanent
directory capacity. The ordinary process directory fits 32 gates per
page and the diagnostic build fits 16. Both grow on demand.

The eight-CPU lifetime profile dropped from 31,736 queued acquisitions
in `leaves` to 16 in `reserve2`. The two-boot `fifo` comparison against
P0.6 raised the eight-CPU rate from 241,805 to 615,824 lifetimes per
billion ticks. The typical p99 fell from 40,733 to 13,760. At four CPUs
interference still lost both pairs and at two CPUs cross-channel RPC
lost both. These are intermediate controls. The historical bests of
697,228 lifetimes at eight CPUs and 3.39M cross-channel RPCs at two
remain in the [ledger](../../baselines.md).

### Progress under unequal placement

Use four pairs with six vCPUs, changing only the host pin list. The
minimum counts completed joins by the slowest worker when the first
worker finishes 256. The last column measures the slowest worker's own
elapsed interval. Both values are medians.

| Host CPUs | P0.6 minimum | Bounded minimum | Slowest interval, P0.6 → bounded |
| --- | ---: | ---: | ---: |
| 0 2 4 6 8 10 | 253 | 242.5 | 5,968,825 → 2,340,562 |
| 0 1 2 3 4 5 | 255 | 247 | 5,779,627 → 3,213,514 |
| 0 2 4 6 1 3 | 246 | 178 | 5,961,189 → 3,205,410 |

With equal placement the slowest lane is close to the first. Mixing
shared and unshared cores makes the gap much larger even when holding
the vCPU count constant. A common queue tends to keep all workers in
step by delaying the faster workers. Removing it improves absolute
completion even for the slowest lane. The allocator does not guarantee
FIFO order. These observations do not guarantee fairness at saturation.
