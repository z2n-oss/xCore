# Request identity in KVM

The [subject contract](../specs/subjects.md) adds a protected admission
snapshot to IPC. The question was whether **ordinary** IPC pays for
looking up user credentials, and whether a server asking for the
revision on every message can afford the extra trap.

## Method

The [samples](subjects.csv) keep the nine measured runs after warmup
from each boot. Each comparison reversed order on a second boot per
image. Measurements use Clang 23.1.7 release images, QEMU 11.2.0,
KVM, q35, 256 MiB and host CPUs 0, 2, 4 and 6 in order, one hardware
thread per physical core. Two-vCPU runs use the first two. Each run
passed serial transcript and resource checks. Elapsed counts and
per-run p99 are in TSC ticks. A lower value is better. RPC rates
count completed requests per billion ticks. Use the median of the
18 samples, including both slow and fast modes. The two boot medians
indicate variability. Different workloads must be compared separately.

| Variant | Source patch | Volume SHA-256 prefix | Change |
| --- | --- | --- | --- |
| base | d83abbe | dd2877ab3e97 | Original image |
| m1 | 42808fd0514 | 782ffae63000 | Admission replaces the redundant request position |
| control | 42808fd0514 | a5459e29c761 | Same image with the original channels executable restored |
| split | e47a6707874 | 8d4f93cc1a61 | Place admission before correlation to keep writable fields together |
| aligned | ebab1fd3839 | d19bd2e01691 | One line per credit, mutable queue header last |
| deadline | 5cb22a4426b | 531f5b005f27 | Aligned credits and the exclusive deadlines from da017d0 |

The driver is identical throughout (SHA-256 prefix a214d832f84e).
All patch prefixes refer to deltas from d83abbe. The workload-only
control replaces the channels entry in the M1 archive with the exact
original ELF, keeping the other programs and wire layout unchanged.
The aligned and split comparisons retain the entire M1 user archive
byte for byte.

## Initial observation

Local channels took 1.55 and 1.62 million ticks on two and four CPUs,
down from 1.59 and 1.65 million. The two-CPU cross-process median grew
from 3.11 to 3.57 million. Four-CPU grants grew from 6.12 to 9.47
million with a median p99 of 53,894, up from 34,771. Both pairs showed
these losses. Individual four-CPU grant boot medians ranged from
6.07 to 8.68 million even on the unchanged base. This motivated
a separate check of the workload, record layout and merged deadlines.

The optional subjects workload queries the revision once per delivered
request. It took 4.58 and 6.31 million ticks on two and four CPUs.
The ordinary cross-process workload took 3.57 and 3.50 million in
the initial series. These are separate boots. They show the cost of
querying every message, including the additional trap and ownership
checks. They do not isolate the cost of the field load. Services can
pay that cost at an authorization boundary. Ordinary RPC and established
open descriptions need no such lookup.

## Credit layout and separate verification

M1 replaced a second kernel counter with the trusted, monotonically
increasing submission position. A reply credit still carries the full
thread generation, correlation and receiver. The current subject and
one-use permission fit in the former position word. The change initially
left the first 24 bytes of a credit in the mutable queue header's line.
Adjacent credits then shared a line. Putting the array first and aligning
the queue member in Thread makes each credit a separate cache line without
padding every queue to a line multiple. Process, Thread, Capability,
Request, Submission and Event remain 3,904, 2,048, 24, 64, 248 and
248 bytes respectively. Queue shrank from 1,072 to 1,064 bytes.

| Probe | Two-CPU cross elapsed | Cross p99 | Four-CPU grants elapsed | Grants p99 |
| --- | ---: | ---: | ---: | ---: |
| base | 3,112,781 | 14,266 | 6,339,323 | 35,948 |
| m1 | 3,097,313 | 14,696 | 6,818,089 | 35,804 |
| control | 3,405,194 | 14,671 | 6,692,963 | 33,715 |
| split | 3,098,968 | 13,424 | 7,253,394 | 37,823 |
| aligned | 3,109,940 | 13,595 | 6,313,904 | 33,761 |
| deadline | 3,115,317 | 15,715 | 7,586,974 | 40,933 |

The initial cross loss did not recur on the identical image. Moving only
the writable fields failed to repair grants. Alignment cut 144 text
bytes and avoided the two-line split in both directions. The next
series used three images and reversed order again. Aligned and deadline
finished grants in 6.85 and 6.74 million against 6.96 million for
base. The two aligned boot medians still differed sharply, 6.14 and
10.28 million. The data support fixing the shared layout but cannot
attribute every slow boot to a particular cache miss.

Mixed Echo and tmpfs took 13.47 million for base, 13.49 for aligned
and 13.22 for deadline. Short mixed-destination trace D remained slower
in both pairs. Deadline took 1.42 million versus 1.35 million with p99
13,328 versus 11,874. Four-CPU local channel p99 rose to 8,369 from
7,186. The final check separates user code from delivery work with a
fresh, independent trace F reserved for validation.

## Final ablation

Every variant below includes the aligned deadline kernel changes.
The legacy control reuses both original guest benchmarks. Other
variants keep the entire deadline archive. LLVM assembly showed two
zero stores to the list hook immediately before insertion rewrote
both pointers. The hooks variant lets insertion initialize the links.
The consent variant puts the two permission bits before the revision,
removing the 62-bit immediate mask on admission. The compact variant
combines both. No submission format, lock, branch on traffic, CPU
placement or polling policy changed.

| Variant | Source patch | Volume SHA-256 prefix | Kernel text bytes |
| --- | --- | --- | ---: |
| deadline | 5cb22a4426b | 531f5b005f27 | 177,412 |
| legacy | 5cb22a4426b | d8a06b0cd767 | 177,412 |
| hooks | 9ef6b8f01f4 | fd90c49016ce | 177,396 |
| consent | 942af95b57d | 9996fdefa0f5 | 177,396 |
| compact | d1ac44efae5 | 17b12507f736 | 177,364 |

| Four CPUs | Trace D elapsed | Trace D p99 | Local elapsed | Local p99 |
| --- | ---: | ---: | ---: | ---: |
| base | 1,356,123 | 11,444 | 1,689,557 | 7,445 |
| deadline | 1,497,529 | 13,442 | 1,569,909 | 7,428 |
| legacy | 1,399,169 | 11,712 | 1,582,166 | 7,577 |
| hooks | 1,482,609 | 13,396 | 1,608,378 | 7,516 |
| consent | 1,466,983 | 13,868 | 1,604,942 | 7,326 |
| compact | 1,418,620 | 12,606 | 1,625,276 | 7,914 |

Keep compact. It cuts redundant work without a new path, reduces text
and partly recovers the loss on trace D. Both trace D boot medians
remain higher than base, 1,458,968 and 1,389,030 versus 1,332,624
and 1,362,940. Across samples this costs 4.6% elapsed and 10.2% p99.
Restoring the original guest ELF with the same deadline kernel also
reduces that loss. Compare the three holdout text sections before
relocation. Both builds emit the same bytes for serve (993 bytes),
Client::run (1,343) and Client::exchange (1,518). There is no extra
identity branch in these loops. The difference is sensitive to code
outside those sections or its layout. Its exact cause remains open.
No traffic-specific policy or padding was introduced to chase it.

## Independent comparison

The last table compares compact with the paired base on four CPUs.
The two right columns give elapsed time from the [history
ledger](baselines.md), including earlier performance peaks.
The channels and D rows use the final ablation. Trace F first ran
after selecting compact.

| Workload | Base elapsed | Compact elapsed | Base p99 | Compact p99 | Previous elapsed | Earlier best elapsed |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Channels | 1,689,557 | 1,625,276 | 7,445 | 7,914 | 1,567,302 | 1,502,758 |
| Cross | 3,572,758 | 3,574,056 | 16,085 | 17,489 | 3,464,542 | 2,474,196 |
| Grants | 6,461,862 | 6,766,821 | 34,219 | 33,439 | 6,714,881 | 5,606,531 |
| D | 1,356,123 | 1,418,620 | 11,444 | 12,606 | 1,419,413 | 1,186,113 |
| F | 5,156,704 | 4,997,845 | 45,464 | 43,431 | 5,050,663 | 4,555,675 |
| Echo and tmpfs | 13,337,477 | 13,433,640 | — | — | 12,714,163 | 11,869,955 |

F improved in both boots. Grants lost 4.7% in aggregate with one
slower pair. Both final mixed boots lost time (0.7% aggregate), while
the earlier two comparisons of deadline and M1 were faster. Treat that
small difference as a cost to track. The independent results leave the
earlier bests in place. The explicit revision lookup still adds a trap
and two-owner validation. On the same selected image with the same
client it raises elapsed ticks from 3,047,501 to 4,592,139 on two
CPUs and from 3,568,927 to 5,495,052 on four. Avoid repeating that
check once an operation has established its own authority.

The release kernel grew from 176,116 to 177,364 text bytes, 7,138
to 7,250 read-only bytes and 46,580 to 46,596 BSS bytes. Host IPC
tests passed ASan and UBSan, including revision exhaustion, tampered
submissions, stale grants and cancellation. Job ownership, coroutine
and supervisor host tests passed. KVM passed construction, adoption
and request recovery with the initial M1 and selected kernels. The full
comparison covers 156 boots and 1,404 samples.
