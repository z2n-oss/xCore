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
