# Concurrent user allocation

The [heap](../../../plans/heap.md) now gives each partial list its own
cache line and mutex. A live block names that owner. A 64-bit mask in the
page header covers all the available strides. The final free removes the
page under the class lock, then drops the mapping outside it. No thread
keeps empty pages or depends on the allocating thread staying alive.

## Method

[heapbench](../../../../user/bench/heapbench.cpp) starts one pinned thread per
vCPU and checks both ends of each allocation. A lane replaces 1,024 objects,
keeping 16 alive. The remote case fills batches of 16, then frees a
neighbor's batch. Its operation latency adds both legs without the
barriers. Elapsed TSC includes coordination. Each timed guest runs nine
iterations. The tables compare medians over two boots in opposite orders.
Lock diagnostics use separate boots. Smaller numbers are better throughout.

The four studies used 357 KVM boots including diagnostics. See the
[build identities](builds.csv), [screening medians](variants.csv) and
[diagnostics](locks.csv). Every build used the same kernel. The first
study added the workload, the second also carried expanded correctness
tests. The `base` build retained the allocator from `original`.

## Why split the list and shorten its critical section?

1. In `lists`, `single` sent one-object slabs directly to the VM.
   `headers` initialized only consumed headers. `packed` split the lock
   by class. `aligned` separated adjacent owners. Compared with `original`,
   the last cut mixed elapsed time by 33–72% but lost as much as 13.5%
   in two-CPU same-size turnover and raised remote tails.
2. In `link`, `lines` repeated the split. `full` tried eager headers.
   `assigned` went straight from a private header to its owner before
   consulting shared page state. `bits` replaced pointer chasing and
   per-stride formatting with one mask. It recovered most of the
   same-size loss. Returning empty pages still nested a VM operation
   under the contended lock.
3. In `verify`, `deferred` moved that operation outside the guard.
   Remote p99 fell 35–37% from the original on independent placements.
   In `confirm`, eight-CPU diagnostic address-wait acquisitions fell
   from 56,894 to 18,359, queued VM acquisitions from 15,675 to 8,399
   and VM wait TSC from 91.3M to 57.0M. These totals include the driver
   and services. Use them as indicators of queue pressure.

## Confirmation

Each cell gives the change in elapsed TSC and p99 operation TSC from
the original allocator. Links provide the per-iteration observations.

| Workload | 2 CPUs | 4 CPUs | 8 CPUs |
| --- | ---: | ---: | ---: |
| [40 bytes](confirm/heap_same.csv) | −9.1%, −6.2% | −12.7%, −6.3% | −7.0%, −7.4% |
| [Five size classes](confirm/heap_mixed.csv) | −39.9%, −13.9% | −58.4%, −15.0% | −73.4%, −42.5% |
| [Cross-thread batches](confirm/heap_remote.csv) | −26.6%, −67.0% | −25.6%, +1.1% | −46.1%, −37.3% |
| [1,320 bytes](confirm/heap_pages.csv) | −16.4%, −43.8% | −27.7%, −82.9% | −25.6%, −76.5% |

| Independent workload | 3 CPUs | 5 CPUs | 7 CPUs |
| --- | ---: | ---: | ---: |
| [Five size classes](verify/heap_mixed.csv) | −52.3%, −9.7% | −74.9%, −44.4% | −75.4%, −45.8% |
| [Cross-thread batches](verify/heap_remote.csv) | −33.6%, −36.7% | −43.1%, −35.0% | −45.6%, −36.1% |
| [11–1,611 bytes, migration halfway](verify/heap_shifted.csv) | −34.4%, −52.6% | −40.7%, −50.4% | −45.2%, −54.8% |

The two four-CPU pairs disagree on the sign of the remaining remote
p99 change. Five-CPU mixed p99 is slightly better for `bits` than for
`deferred`. Keeping a VM operation under a class lock would also restore
the repeated remote penalty. Keep the shorter section. Same-class traffic
still serializes and creating a new slab still needs a VM call. There is
no evidence here to justify a second ownership protocol for local caches.
