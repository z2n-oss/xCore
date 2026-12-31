# Supervisor capacity and event costs

The [host benchmark](../../../../bench/services.cpp) uses the production
child registry, service compiler and lifecycle state machine. It asks how
much work init must do between kernel calls as its population grows.
[All 648 observations](services.csv) include the input size, synthetic
PID width, batch size, latency percentiles and checksum.

## Child tracking

Times are in nanoseconds per operation. Each cell is the median of four
trial medians. The 32-bit traces replay identical keys on all versions.
The 64-bit traces keep the same logical choices and move the generation
from the upper 16 bits to the upper 32 bits. Old and new generations can
both be present before init receives the previous exit.

| Operation | Live entries | PID bits | Legacy | Registry | Graph | Tuned |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Replace after exit | 6 | 32 | 4.4 | 61.4 | 60.7 | 46.2 |
| Birth before exit | 6 | 32 | 19.7 | 60.0 | 59.2 | 44.4 |
| Hit plus miss | 6 | 32 | 15.5 | 11.9 | 11.9 | 12.0 |
| Full list | 6 | 32 | 28 | 78 | 78 | 79 |
| Replace after exit | 47 | 32 | 4.3 | 119.0 | 118.2 | 101.5 |
| Birth before exit | 47 | 32 | 37.0 | 111.0 | 111.1 | 86.3 |
| Hit plus miss | 47 | 32 | 33.9 | 27.4 | 27.5 | 27.6 |
| Full list | 47 | 32 | 141 | 973 | 966 | 974 |
| Replace after exit | 137 | 64 | — | 148.7 | 148.2 | 129.5 |
| Birth before exit | 137 | 64 | — | 141.1 | 141.6 | 115.2 |
| Replace after exit | 1,021 | 64 | — | 198.1 | 196.6 | 169.0 |
| Birth before exit | 1,021 | 64 | — | 195.1 | 195.0 | 166.1 |
| Hit plus miss | 1,021 | 64 | — | 56.0 | 54.4 | 57.1 |
| Full list | 1,021 | 64 | — | 40,500 | 40,538 | 40,702 |

The fixed table often had a direct hit with these keys. It allocated
nothing for a birth and could enumerate a machine word of live slots.
Its displaced entries needed a scan. The new registry allocates stable
records and uses an AVL tree keyed by complete PID. Listing asks for
the strict successor of the cursor at each step so removal of the prior
PID is safe. This costs O(n log n) for a complete listing. The small
population costs for replacement and listing remain above the historical
best. The legacy 47-entry case exercises the table in isolation, above
the old kernel's simultaneous process limit.

The tuned tree owns all attached records together. A draft or detached
record has a separate RAII owner. Rotations change topology without
releasing records. Ancestors need repair only when subtree height
changes. Both mutation traces improved in all four paired trials at every
size against Graph. A compressed digital search tree was faster for
births in exploratory runs. It lost on mixed lookups and on large ordered
listings. The selected AVL keeps one record per child and a predictable
search depth. Those exploratory prototypes are excluded from these CSVs.

The 1,021-entry query cost grew in all four trials and four
[additional seeds](services-check.csv). The same check includes a smaller
drift in the 47-entry listing. Both AVL versions produced the same tree
shapes and path lengths on all eight seeds. Their query loops compiled
to the same instructions apart from addresses. Varying link order and
restoring the old destruction order did not consistently remove the gap.
In a local control with the same node addresses and a linker-folded query
function, the direction depended on which table ran first. The cause in
the original host runs remains open. Do not infer guest latency from it.

## Service decisions

A graph of size n has serial, shell, n − 3 one-shot prerequisites and a
manual collector. The clock is simulated and the launch adapter returns
immediately. Startup completes before timing. An idle step checks for
work and asks when init should wake. A ready step runs the collector
again. A recheck starts one prerequisite, requests the collector before
the prerequisite finishes, then completes both. Both active steps finish
with the idle check.

| Operation | Units | Legacy | Registry | Graph | Tuned |
| --- | ---: | ---: | ---: | ---: | ---: |
| Idle | 5 | 11.4 | 11.5 | 3.6 | 3.6 |
| Ready | 5 | 25.6 | 29.4 | 42.9 | 37.4 |
| Recheck | 5 | 37.2 | 40.2 | 85.8 | 74.8 |
| Idle | 22 | 48.8 | 45.7 | 3.6 | 3.6 |
| Ready | 22 | 96.9 | 99.3 | 66.9 | 47.5 |
| Recheck | 22 | 142.9 | 146.3 | 121.4 | 105.8 |
| Idle | 1,021 | — | — | 3.6 | 3.6 |
| Ready | 1,021 | — | — | 732.5 | 79.7 |
| Recheck | 1,021 | — | — | 858.8 | 808.8 |

Index maintenance costs more than a short scan on the smallest active
graphs. Idle work is constant. Carrying the new subtree minimum upward
avoids a reload and stops at an unchanged deadline. A unit with all
prerequisites satisfied skips the activation walk. A blocked activation
still checks its direct prerequisites for inactive services. That cost
is visible in Recheck. Tracking a separate count of inactive prerequisites
helped wide collectors in a local experiment, but it made every activation
and stop update all direct followers, including on a failed start. A
separate fan-out test regressed. Keep the single readiness count.

## Method and limits

Measurements used Clang 23.1.7, one host thread pinned to logical CPU 11
at nice 19 and the host allocator. Seeds 1 through 4 rotate which version
runs first. The replace trace chooses uniformly. Overlap squares the
sample and divides by the population to concentrate reuse at lower
indices. Query checks a live PID and an absent generation after both
mutation traces. List enumerates the whole registry. Workload choices
are generated before timing. Allocation, release and result checks during
the timed operation count. The checksums agree across matched logical
inputs.

Eight warmup batches precede 257 timed batches for each row. The p50,
p95 and p99 columns measure elapsed nanoseconds per operation averaged
within a batch. They include time spent off CPU. The tuned 1,021-entry
list had a median around 41 microseconds and a median of trial p99s
above 1.5 milliseconds. Keep those tails visible. Guest allocation, IPC,
scheduling, process startup and end-to-end console response require
separate measurements.

## Reproduction

For the current tree, build in release mode and pass a seed.

```sh
xmake build supervisor-bench
taskset -c 11 nice -n 19 build/release/supervisor-bench 1
```

Historical runs use the driver from `90b4eee` with the production headers
listed below. That driver builds its catalog with the original XCAR
format. The Graph and Tuned measurements used their staged supervisor
sources over `c16dc2d`.

| CSV stage | Restore commit | Change |
| --- | --- | --- |
| `legacy` | `104b03e` | Fixed process table and 24-unit graph |
| `registry` | `4334208` | Full PID identity and AVL child ownership |
| `graph` | `b8acf84` | XCSU v2, reverse edges and indexed deadlines |
| `tuned` | `dfbe63f` | AVL height propagation and deadline updates |

Run the following Bash commands from the repository root. Pick another
available CPU if needed and record that change. The isolated comparison
uses the measurement flags shown here. Each restore touches only the
temporary directory.

```bash
set -euo pipefail
scratch=$(mktemp -d)
stages=(legacy registry graph tuned)
revisions=(104b03e 4334208 b8acf84 dfbe63f)
for i in 0 1 2 3
do
    dir="$scratch/${stages[i]}"
    mkdir -p "$dir/bench"
    git archive "${revisions[i]}" include user/supervisor tools/manifest.hpp |
        tar -xf - -C "$dir"
    git show 90b4eee:bench/services.cpp > "$dir/bench/services.cpp"
    (
        cd "$dir"
        taskset -c 11 nice -n 19 clang++ -std=c++26 -O2 -Wall -Wextra -Werror \
            -fuse-ld=lld -Wl,--threads=1 -Iinclude -Iuser bench/services.cpp \
            -o supervisor-bench
    )
done
sample_supervisor() {
    taskset -c 11 nice -n 19 "$scratch/$1/supervisor-bench" "$2" |
        sed -e '1d' -e "s/^/$1,$2,/"
}
out="$scratch/services.csv"
head -n1 docs/benchmarks/coordination/capacity/services.csv > "$out"
for seed in 1 2 3 4
do
    for i in 0 1 2 3
    do
        sample_supervisor "${stages[(seed + i - 1) % 4]}" "$seed" >> "$out"
    done
done
check="$scratch/services-check.csv"
head -n1 "$out" > "$check"
for seed in 5 6 7 8
do
    for i in 0 1
    do
        sample_supervisor "${stages[2 + (seed + i - 1) % 2]}" "$seed" |
            awk -F, '$3=="query" && $4==1021 || $3=="list" && $4==47 && $5==32' >> "$check"
    done
done
printf '%s\n' "$out" "$check"
```
