# Native command cost

The [recovery shell](../../specs/coreutils.md) now launches file tools as
ordinary applications. This gives each invocation its own address space,
grants, foreground job and failure boundary. It also costs more than doing
the operation in the shell. This comparison measures that trade-off.
It makes no claim about the cost of GNU Coreutils or a POSIX port.

## Inputs

| Release build | Change | Shell bytes | Archive bytes | Single EFI bytes |
| --- | --- | ---: | ---: | ---: |
| `14c0bbd` | Built-in file commands | 74,424 | 1,282,048 | 1,544,704 |
| `5ed9153` | 23 native executables and variable launch records | 65,160 | 1,642,496 | 1,905,152 |
| `d3ab5f7` | Owner returns open information with the lease | 65,160 | 1,638,400 | 1,901,056 |
| `2613213` | Operand and empty-file fixes, size check only | 64,952 | 1,638,400 | 1,901,056 |

Build the `image` and `efi` targets with xmake in release mode. Use q35,
KVM with the host CPU, 256 MiB, OVMF, the read-only split-file image,
no system disk and QEMU serial stdio. There is no login in this workload.
The three timed archive SHA-256 prefixes are `40ca8b452430`, `5c085fd3be7d` and
`3765592116a0`, respectively. A source-only directory reorganization
reproduced the second image byte for byte.

At each boot, run `write /tmp/profile input`. Send a single command
terminated by CR. Use host monotonic time from the send through the next
`xcore> ` prompt, including echo and output. Check the text and reject
errors. In each set run three warmup sweeps then 50 measured sweeps,
alternating forward and reverse order and reversing the first sweep on
even pairs. Use four consecutive pairs per CPU count with the build
order AB, BA, AB, BA. Shut down between boots. The two experiments use
different command sets. Keep their controls separate.

The [measurements](coreutils.csv) retain the pooled nearest-rank p50,
p95, p99 and maximum in nanoseconds, plus each boot's median. Each cell
below shows pooled **p50 / p99 in microseconds** for 200 invocations.
A p99 at this sample size is sensitive to a few slow operations.

## Launching an executable

| Command in sweep order | Two CPUs, built in | Two, executable | Four, built in | Four, executable |
| --- | ---: | ---: | ---: | ---: |
| `pwd` | 157 / 197 | 186 / 201 | 157 / 188 | 190 / 280 |
| `ls /tmp` | 295 / 368 | 337 / 382 | 295 / 355 | 345 / 415 |
| `cat /tmp/profile` | 422 / 544 | 478 / 556 | 422 / 489 | 490 / 576 |
| `hello probe` (application in both) | 515 / 603 | 514 / 576 | 530 / 676 | 521 / 621 |

The first three commands took longer in all paired boot medians.
Even `pwd`, which needs no filesystem call, now creates a job, constructs
a process, starts its runtime, writes to the console and exits. The
existing application control does not show a similar increase. The
difference includes execution, scheduling and serial traffic. It cannot
isolate an individual syscall. The initial `cat` also opens a stable
lease and queries its size, protecting a multi-read operation from path
replacement.

## Removing follow-up queries

The owner already has the selected object, byte length and permissions
when it binds a lease. Return these in unused reply words. This saves
one request for `cat` and two for `cp`. No per-client predictor, retained
path cache or new service is needed. The copy covers an existing
destination after warmup. The independent boot-file read crosses the
inline payload limit. `pwd` does no file I/O.

| Command in sweep order | Two CPUs, separate queries | Two, combined | Four, separate | Four, combined |
| --- | ---: | ---: | ---: | ---: |
| `cat /tmp/profile` | 478 / 642 | 472 / 600 | 493 / 566 | 490 / 622 |
| `cp /tmp/profile /tmp/dup` | 603 / 811 | 591 / 776 | 624 / 708 | 606 / 772 |
| `cat /boot/welcome.txt` | 1,616 / 1,958 | 1,596 / 1,778 | 1,624 / 1,966 | 1,627 / 1,963 |
| `pwd` | 192 / 236 | 183 / 233 | 203 / 248 | 213 / 259 |

The small file commands improve slightly in the pooled medians. Four-CPU
p99 worsens for the two short file commands. Per-boot changes vary in
direction, and even the unchanged control shifts. The measurements
support no general tail-latency claim. Retain the simpler request
sequence for its fixed reduction in work and consistent observation
at open. The separate address space and lifecycle remain a measurable
interactive cost. Keeping two implementations or retaining a privileged
worker for each command would forfeit the chosen isolation boundary.

The independent [root I/O exercise](../storage/root.md) still passed
both input orders and offline checks. For the 3 MiB sequential case
at `d3ab5f7`, writes reached 12.59 / 12.39 MiB/s and reads reached
62.30 / 59.64 MiB/s. The two orders used 6,758 / 6,759 submissions.
The earlier metadata-page build reached 12.37 / 12.63 and 64.82 /
65.34 MiB/s with 6,758 submissions. Keep the earlier read result as
the reference. The timed read loop contains neither shell execution
nor an open. A single boot cannot establish the cause of that variation.
The final integration check at `2613213` gave 12.45 / 12.15 MiB/s writes
and 65.66 / 64.78 MiB/s reads for the same 6,758 / 6,759 submissions.
The earlier read difference did not recur. [Both checks](command-root.csv)
record guest times in nanoseconds. The submission count covers the
whole write and read pair. Count it once per order. Stop here unless
independent measurements reproduce a regression.
