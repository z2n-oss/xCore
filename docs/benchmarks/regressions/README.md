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
