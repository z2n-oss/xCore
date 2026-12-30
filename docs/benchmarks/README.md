# Choosing kernel indexes

## Address ranges

The profiling build records actual kernel operations without putting counters
in the normal boot image. Reproduce a sample in a release build with KVM.

```sh
xmake f -m release
xmake build profile
XCORE_ACCEL=kvm XCORE_CPUS=4 xmake run profile
xmake build index-bench
xmake test index-bench/indexes
build/release/index-bench build/release/index-4.trace build/release/boot.xar 42 > four.csv
```

Use eight CPUs, `index-8.trace` and seed 97531 for the second run. Keep each
trace with its own boot archive. Set `XCORE_BENCH_CPU` to pin the replay to
a particular allowed host CPU. The default pins the calling CPU.

The [four-CPU recording](ranges-4.csv) and [eight-CPU recording](ranges-8.csv)
came from the pre-index system. Replay grouped operations by address space,
preserved their order within each space, folded consecutive insertion searches
and modeled teardown as individual erases. The production kernel can discard
a whole index without balancing it. The mixed sets had 7,337 and 10,759
operations, peaking at 46 and 70 live ranges. Subsequent builds may record
different operations and counts.

| Candidate | Four-CPU mix | Eight-CPU mix | Lookup 4096 | Edit 4096 | Gap 4096 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ordered list | 9.37 | 18.72 | 8007 | 5354 | 12059 |
| Sorted vector | 10.28 | 13.48 | 36 | 401 | 2004 |
| AVL | 13.28 | 17.60 | 46 | 114 | 1455 |
| Red-black | 11.22 | 16.43 | 42 | 97 | 1602 |
| B+ fanout 16, linear | 12.62 | 22.30 | 46 | 90 | 575 |
| B+ fanout 32, four-key steps | 12.69 | 22.30 | 47 | 92 | 482 |
| **Inline 127 then red-black** | **7.74** | **11.12** | 42 | 98 | 1594 |

Numbers are median **host nanoseconds per index operation**. The last three
columns are synthetic workloads with the second seed. Edits count a search,
an erase and an insert as three operations. Gaps vary size, starting address,
alignment and phase. The B+ tree groups hole widths together and wins the
highly fragmented gap test. A sorted vector has very cheap searches but moves
an increasing amount of data per edit.

The selected index reserves 3,048 bytes of inline entries per address space.
It bulk-builds a balanced intrusive tree on the next insertion. The existing
records carry all tree links and the widest preceding gap in each subtree.
After the records for two possible splits are reserved, an edit cannot fail
to allocate an index block. A phase mismatch can still require visiting
multiple candidate holes. The 127-entry choice uses both recordings, so the
second recording is a cross-check and has influenced tuning.

The x86-64 host reported Intel family 6 model 186. Replay used CPU 5, Clang
23.1.7, release optimization, loop and SLP vectorization disabled, preallocated
records and a pool for B+ blocks. The inline and B+ variants use xCore's
overlap-safe copy routine. The vector is a hosted control. The runner checks
every answer against a separate ordered-map model, warms up for at least
0.5 ms and takes nine shuffled samples of at least 3 ms each. CSV byte counts
cover the table, cache, live records and index storage when the peak count
was first reached. They exclude allocator slack and the replay driver.

For an end-to-end check, `vmtest stress` reserves 1,024 disjoint ranges, splits
each into three, checks an overlap, merges and removes each range in permuted
order. On two KVM CPUs the same test source gave these three-run medians in
guest TSC ticks per range. The comparison includes scalar memory primitives
and local coalescing as well as the index. Independent guest runs are noisy.

| Kernel | Map | Split and check conflict | Merge and unmap |
| --- | ---: | ---: | ---: |
| 8c4b110 with the new test | 6653 | 42507 | 30662 |
| Inline 127 with tree promotion | 3185 | 5503 | 4797 |
