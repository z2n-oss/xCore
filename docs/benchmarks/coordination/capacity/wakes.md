# Wake target storage

The control at `e88dc78` keeps a linked list of nonempty destination
words per issuer. Each word and link occupy 16 bytes. The compact
candidate stores masks and touched indices in parallel arrays, using
10 bytes per word plus a count. Rows are rounded to 64 bytes. The inline
candidate embeds the first word and needs no external row on machines
with up to 64 CPUs.

## KVM comparisons

All three images used the same boot archive and drivers on 2, 4 and 8
vCPUs, pinned in order to host CPUs 0, 2, 4, 6, 8, 10, 1, 3. Each timed
boot contributed nine samples after warmup. The [first series](../wakewords/channels.csv)
used two orders for cross, [relays](../wakewords/relays.csv) and
[dispatch](../wakewords/dispatch.csv), plus one cross lock profile per
image and topology, for 63 boots. The [repeat](../wakecompare/channels.csv)
used four orders for cross and [relays](../wakecompare/relays.csv), plus
one relay lock profile per image and topology, for 81 boots. The repeat
used the same binaries under shorter labels. Controls were `rowbase` and
`cpb` respectively.

Changes below compare guest sample medians to the control in the same
series on eight CPUs. Higher rate and lower elapsed time and p99 are better.

| Candidate | Cross rate | Cross p99 | Relay elapsed | Relay p99 |
| --- | ---: | ---: | ---: | ---: |
| rowcompact | +6.1% | −9.4% | +4.2% | +77.7% |
| rowinline | +4.4% | −7.2% | +192.4% | +256.8% |
| cpc | +0.2% | −1.8% | +2.3% | −2.8% |
| cpi | +0.3% | −2.0% | +7.1% | −4.7% |

The repeat lost most of the cross gain. Inline relay p99 rose 83.4% on
two CPUs and 58.1% on four. Compact cross p99 on four CPUs went from
−3.4% to +9.4%. Poll hits exceeded 99% even in slow eight-CPU relay
runs. Within one inline boot the sample median rose from 2,718 to
9,790 TSC ticks. The measurements do not isolate the cause of the drift.
Keep the linked rows. Both trials remain references in the history.

A separate host model replaced the matrix with intrusive pending
notifications. It passed TSan and a bounded sequentially consistent
exploration of 88,432 states. A delayed issuer could hold up unrelated
control notifications coalesced behind it. Interleaved producers also
required extra exchanges and repeated drains. This design stopped before
guest measurement.
