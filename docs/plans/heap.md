# User ownership and allocator concurrency

C7 follows [process recovery](construction.md). Keep heap allocation
independent of the request executor. The CRT needs heap services during
bootstrap and thread teardown, including when no executor exists.

## Starting point

| Operation | Current owner and cost | Decision to test |
| --- | --- | --- |
| Small allocation and release | One lock for every partial list. Empty pages are returned immediately. The largest class has just one usable block. | Exclude the one-block class, construct only consumed headers and compare one lock with one owner per size class. |
| Large or over-aligned object | Private VM reservation with an inline ownership header. | Keep it independent. No thread affinity or cache. Check boundaries and overflow. |
| Process callback registration | The callback list lock can nest the allocator. A detached callback runs outside both locks. | Fork takes the callback guard first, then the heap in ascending order, and unwinds in reverse in both copies. |
| Thread cleanup | TLS callbacks can free objects, including after migration. | The last payload pins its page regardless of which thread returns it. No owner points into another thread's TCB. |
| Service IPC | One queue pair per thread. Shell foreground manually tracks two requests. The file client issues one exclusive call per read. | Input echo already batches printable runs. Move continuation ownership into C8. Keep direct batched interfaces. |
| Supervision and tmpfs | Single event owners commit dependency or directory state. Init observes births and exits. | Avoid adding locks to single writers. Check repeated name lookups, copied bytes and exclusive calls during C8. |

## Independent checks

- Compare equal-size turnover, mixed-sized live sets and cross-thread
  frees. Keep the same allocation sequence, thread count and object
  checks in every build. Record elapsed TSC, latency and slowest lane.
  Inspect the diagnostic lock counts separately from release timing.
- Reserve an independent allocation sequence and a different placement
  for acceptance. Include page pressure, delayed frees after owner exit,
  thread migration, fork with active allocators, teardown and reuse after
  returning to idle. Warm lazy program pages before exact comparisons.
- A class guard protects its partial list and each block list. A live
  block keeps its page and immutable size class readable before taking
  the guard. No concurrent operation owns the same payload. Freeing
  the final block unmaps exactly one page. No locks or memory ownership
  transfer implicitly at process exit.
- Isolate list partitioning and cache-line alignment. A per-thread cache
  needs a measured reason and a viable owner-exit, fork and pressure
  protocol. Stop after one comparison, one correction for a reproducible
  loss and one independent confirmation. Do not tune size thresholds
  against the driver.

## Outcome

The [four KVM studies](../benchmarks/coordination/heap/README.md)
selected a mask per page, one partial list per class and release outside
the guard. A class owns both the list and each mask change. Direct pages
and detached pages need no class lock. There is no worker-exit drain.
The [fork boundary](../specs/runtime.md) covers list consistency in both
copies. The volume test compares warm counts after remote return, the VM
test releases allocations from an exited worker and the fork test runs
with a sibling using multiple size classes. The [C8 task scope](coroutines.md) uses bounded frame storage.
