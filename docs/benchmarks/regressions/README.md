# Recovering U9 service performance

The [integrated comparison](../stabilization/README.md#integrated-user-and-kernel-checkpoint)
found a 7.0%, 6.7% and 6.1% increase in time for the same pair of
service clients on 2, 4 and 8 vCPUs. All six pairs agreed. The overall
interval ends when the slower client finishes. Measuring that interval
alone can hide a second regression.

## Finding the responsible change

The [pinned KVM setup](../stabilization/README.md#comparing-two-builds)
uses one VM at a time. Diagnostic builds take two extra timestamps per
client. The first follows the start barrier and the second follows the
last progress store. Each duration sits in the client's own progress
cache line. Both clients still complete 32,768 operations in batches of
16, check every reply and overlap in time. The coordinator prints both
durations after reaping the children. The verifier checks them against
the enclosing wall interval. Use the original uninstrumented clients for
acceptance.

The [16 diagnostic boots](lanes/streams.csv) use two opposite orders,
a warmup and nine samples per boot. Entries below are medians in TSC
ticks. The K6 request ABI differs from U4. Each kernel boots its own
programs. U4, U7 and U9 use byte-identical kernels. The U4 and U7
client binaries are identical. A fresh U9 checkout reproduced the
archived kernel, archive and disk bytes after fixing interpreter link
order. The K6 diagnostic archive also used a different link order for
the inactive dynamic interpreter. The timed programs link statically.

| Stage | Source | Echo, 2 CPUs | tmpfs, 2 CPUs | Echo, 8 CPUs | tmpfs, 8 CPUs |
| --- | --- | ---: | ---: | ---: | ---: |
| K6 | `7a2e0af` | 13,022,302 | 16,939,878 | 13,894,497 | 17,561,606 |
| U4 | `8e9e459` | 14,006,431 | 16,808,371 | 14,699,531 | 17,606,168 |
| U7 | `b5571c1` | 13,945,313 | 17,788,173 | 14,674,099 | 18,341,012 |
| U9 | `7cb7d8b` | 13,918,540 | 17,718,098 | 14,742,938 | 18,300,074 |

The service responsible for the longer wall interval changed between
U4 and U7. The earlier Echo loss is visible only with separate lane
timings. It predates the new tmpfs store.

## Reconstructing each reply

U7 replaced an output parameter with `Result<Message>`. The optimized
build created a separate zeroed message, then copied all 192 bytes to
the returned value. Constructing a successful result directly permits
the compiler to write the message in the caller's return slot. An empty
success still initializes every byte. Two small operations on bounded
names made external calls. Compare the exact component after checking
its terminator and copy only the committed name into the cleared reply.
A reused slot may contain bytes after the terminator. Keep them private.
The change applies to all names and leaves lookup, write publication,
reattachment and the recovery protocol intact.

| [12 boots](fspath/streams.csv) | tmpfs, 2 CPUs | tmpfs, 8 CPUs |
| --- | ---: | ---: |
| U9 | 17,741,833 | 18,299,816 |
| Construct the result directly | 17,106,974 | 17,744,625 |
| Also inline bounded name operations | 16,643,537 | 17,427,474 |

The first change recovers 635 thousand and 555 thousand ticks. The
second recovers another 463 thousand and 317 thousand. Echo stays
within 1% of its control. The recovered time accounts for the observed
tmpfs loss without giving up typed errors or reverting U7.

## Publishing IPC records

Both queue producers can write directly into their unpublished slots.
The original aggregate assignment sometimes materialized a 232-byte
temporary. On both delivery branches Clang emitted two calls to
`memcpy` where one message copy suffices. Construct all fields before
the release store. This includes resetting fields that belong only
to the other kind of entry. The kernel still takes a stable snapshot
of user submissions and holds the original request credit through
completion. Backpressure, cancellation, token checks and reply order
are unchanged.

| [16 boots](direct/streams.csv), after both tmpfs changes | Total, 2 CPUs | Total, 8 CPUs |
| --- | ---: | ---: |
| Original queue writes | 16,904,844 | 17,581,162 |
| Direct submission writes | 16,145,320 | 16,808,008 |
| Direct kernel event writes | 15,217,738 | 15,862,550 |
| Both | 14,337,179 | 14,892,920 |

The two changes help independently. These temporary objects also existed
before U9. Removing them recovers more time than the observed regression.
It does not assign the whole earlier Echo change to a single copy.

## Why the earlier Echo lane changed

[20 boots](echo/streams.csv) break down that earlier interval. The
K6 and U3 (`63f0c4e`) kernels and clients match byte for byte. Echo
rose from 13.17 to 13.58 million ticks on two CPUs and 13.97 to 14.37
million on eight. Keeping mailbox grants private (`82f45ab`) put it
at 13.74 and 14.54 million. Adding ticket identity (`17b596f`) gave
13.73 and 14.56 million. The remaining cancellation and exclusive call
changes brought it to 13.98 and 14.75 million. The first step explains
about half the change. A change to the packet format alone cannot
explain this series.

The switch in Echo still compiles to a jump table. Its code size changed,
moving the following runtime routines by 32 bytes. To check sensitivity
to placement, a diagnostic build retained an uncalled 32-byte function
after the main loop. Only the Echo ELF changed inside each archive.
The old user copy loop moved from offset 48 to 16 within a cache line
on K6 and from 16 to 48 on U3. The [32 layout boots](layout/streams.csv)
reverse the relative order.

| Echo duration | K6 original | K6 shifted | U3 original | U3 shifted |
| --- | ---: | ---: | ---: | ---: |
| 2 CPUs | 13,077,698 | 13,381,202 | 13,543,609 | 13,189,242 |
| 8 CPUs | 13,992,885 | 14,207,224 | 14,310,929 | 13,867,284 |

This isolates a layout effect. Other runtime instructions move too,
so these numbers do not isolate one cache line or a particular hardware
counter. No padding is part of the fix.

[32 more boots](reply/streams.csv) tested two possible costs in U4.
Reading the origin once per batch saved 0.86% and 0.80% on the Echo
lane. Disassembly confirmed one load outside the loop. Moving grant
publication to the caller to elide the empty handle check saved 0.16%
and 0.49%. Even together they changed wall time by less than 0.2%.
Keep one grant publication site and the original lifetime checks. These
effects are too small to account for the later differences unaided.

## Copy implementation

The old 32-byte group used a local byte array as a staging area. Release
code spilled the payload to the stack even in a tight loop. The selected
implementation loads two scalar values before either store, keeps both
in registers and moves in the safe direction for overlap. A short final
group covers the two ends without reading outside the range. The ends
can overlap but always write the same bytes there. A 192-byte message
and a 232-byte record need no overlapping stores. Disjoint blocks at
least 1 KiB use `rep movsb`. No path changes the direction flag.

On this host the user `memcpy` shrank from 966 to 262 bytes and the
kernel version from 1,046 to 328. Only the user build uses vector
registers. The [64 KVM boots](bytecopy/streams.csv) vary the user
archive and kernel separately on top of the direct queue writes.

| Workload | Original | User only | Kernel only | Both |
| --- | ---: | ---: | ---: | ---: |
| 4 CPU streams, total | 14,540,364 | 13,714,987 | 13,897,562 | 13,150,223 |
| 8 CPU streams, total | 15,000,069 | 14,290,548 | 13,932,501 | 13,241,208 |
| 8 CPU Echo lane | 12,023,633 | 11,486,977 | 11,264,913 | 10,762,794 |
| [8 CPU cross, rate](bytecopy/channels.csv) | 7,374,928 | 6,360,798 | 7,543,982 | 7,947,415 |
| [8 CPU shared Echo, p99](bytecopy/contend.csv) | 80,485 | 77,494 | 63,895 | 75,936 |

The kernel-only variant did better on shared Echo p99 in this short
series. The combined change wins on both service intervals and on
eight-CPU cross throughput. Use a single byte primitive across targets
and check the service tail in the longer comparison. The host has ERMS
and FSRM. These measurements apply to this KVM host.

## Original clients and historical controls

The [acceptance matrix](reference/streams.csv) uses K6 (`k6`),
the exact U9 volume (`entry`) and U9 with the three changes above
(`restored`). There is no extra client timing. All 180 boots passed
the payload, resource and shutdown checks. Each workload has four
paired boots per topology in alternating order.

| CPUs | K6, ticks | U9, ticks | Restored, ticks | Change from K6 | Change from U9 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 2 | 16,745,803 | 17,998,128 | 12,635,743 | −24.5% | −29.8% |
| 4 | 17,448,359 | 18,504,904 | 13,194,017 | −24.4% | −28.7% |
| 8 | 17,390,317 | 18,695,789 | 13,315,551 | −23.4% | −28.8% |

All 12 paired boot medians beat both historical controls. This closes
the combined service regression. The table below reports rates per
billion TSC ticks and median per-run batch p99 in ticks.

| Workload | CPUs | K6 rate / p99 | U9 rate / p99 | Restored rate / p99 |
| --- | ---: | ---: | ---: | ---: |
| [Cross](reference/channels.csv) | 2 | 2,210,341 / 16,332 | 2,151,208 / 22,201 | 2,642,729 / 14,479 |
| Cross | 4 | 3,985,576 / 25,266 | 2,740,631 / 28,085 | 3,892,429 / 21,742 |
| Cross | 8 | 6,258,890 / 26,602 | 6,088,108 / 26,517 | 7,591,059 / 21,534 |
| Grants | 2 | 975,696 / 38,612 | 1,249,486 / 31,401 | 1,387,543 / 29,340 |
| Grants | 4 | 1,928,094 / 50,201 | 1,872,424 / 47,438 | 2,232,066 / 41,842 |
| Grants | 8 | 3,819,024 / 53,041 | 3,873,968 / 47,668 | 4,204,494 / 46,046 |
| [Shared grants](reference/fanin.csv) | 2 | 410,266 / 10,245 | 369,105 / 11,394 | 433,878 / 10,175 |
| Shared grants | 4 | 348,422 / 40,072 | 334,679 / 42,409 | 362,816 / 39,349 |
| Shared grants | 8 | 323,688 / 94,183 | 321,904 / 95,442 | 346,448 / 88,411 |

Four-CPU cross has two timing modes. Restored beats K6 in three of
four boot medians and in all four p99 medians. Pooling all samples gives
a rate 2.3% below K6. Keep this case for the next placement experiment.
Compare the [shared Echo phase](reference/contend.csv) separately from
the yields and private wakes that follow it. Its p99 fell from 28,110,
50,777 and 91,015 at K6 to 19,883, 41,038 and 76,467. The two-CPU yield
and private wake tails rose from 2,428 and 657 to 2,465 and 671 across
all four pairs. These remain open for a targeted scheduling comparison.

## Reproduction

Use [the capture workflow](../stabilization/README.md#comparing-two-builds)
with K6 and U9 source revisions above. To reconstruct the corrected U9
tree, apply only the tmpfs, ring producer and byte routine changes to U9
and select the explicit U9 link order. The current branch also includes
the later C1 workload and C2 task identity changes. For the acceptance
matrix use the following command after preparing the three captures.

```sh
d=artifacts/benchmarks/regressions
python3 scripts/compare.py "$d/k6" "$d/entry" "$d/restored" \
  --pin 0 2 4 6 8 10 1 3 --cpus 2 4 8 --tags a b c d \
  --timings streams cross grants fanin_grants contend
```

The local captures have immutable logs and manifests. Use fresh
directories for a new comparison. For the diagnostic series use the
columns in each table in order. The paired boots used 2 and 8 vCPUs
with tags `a b` for lanes, echo, fspath and direct. Layout and reply
used tags `a b c d`. Bytecopy used 4 and 8 vCPUs, tags `a b` and
`streams cross grants contend`. Each directory contains the archive,
kernel, volume, driver, source patch, overrides and SHA-256 digests.
