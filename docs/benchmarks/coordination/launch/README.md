# Process startup and manager replacement

This [construction checkpoint](../../../plans/construction.md) moves the
ordinary ELF loader to user space, gives the manager limited construction
rights and lets it fail independently of init. The most visible extra
cost is the interval between a program's final output and the next
prompt. Recovery needs a durable exit observation before the shell can
collect its result.

## Boot and application launches

Use [startup.py](../../../../scripts/startup.py) from the checkout root.
Supply archived builds and a new output directory. A paired run uses the following command.

```sh
python3 scripts/startup.py "$captures/prior" "$captures/elf" "$captures/split" \
    --output "$results/paired" --cpus 2 8 --tags a b --pin 0 2 4 6 8 10 1 3
```

The [boot table](startup.csv) keeps boot order, image fingerprints,
host nanoseconds and live resource counts. Each run starts a paused
q35 KVM guest with 256 MiB and OVMF. Bind the vCPU threads before
resuming the guest. Reverse both orders and repeat. Measure the first
prompt from QMP continue, wait for the boot probe, warm each program
once and alternate twelve `hello startup` and twelve `dynamic` commands.
The application interval covers the whole serial round trip, including
input echo, execution, user constructors and destructors, exit delivery
and prompt. It cannot isolate loader CPU time.

Medians in the first paired series follow. Each pair of columns uses
the same test input on two and eight vCPUs.

| Build | Prompt ms | hello µs | dynamic µs |
| --- | ---: | ---: | ---: |
| prior, T4 | 495 / 554 | 609 / 628 | 751 / 749 |
| elf, user construction | 497 / 548 | 604 / 620 | 746 / 746 |
| split, separate manager | 488 / 555 | 623 / 652 | 778 / 798 |

The loader move alone kept these medians close to T4. The split added a
process, a thread, eleven handles and a shared recovery object. Ordinary
exit now crosses an additional scheduling boundary. The root can preserve
facts that the manager has yet to commit. That extra work is visible
even when nobody crashes.

## Bounded corrections

A long-poll prototype (`poll`) left a request outstanding on the private
custody port. Under simultaneous child exits, the sampled live request
count changed while the manager rearmed observation. A delivery page
(`page`) with two committed cursors and coalesced notifications removed
that standing request. A two-CPU guest completed twelve successive
channel stress runs. A parent can still collect a child while init holds
its exit record. A warm-up could leave five more pages allocated than
the next wave. Check for deficits during the command and exact recovery
of all six resource counters after repeating the workload at the prompt.

One diagnostic shutdown ended with three bytes of another shutdown
message after the binary lock report. The emulated machine could execute
instructions after the ACPI write. Treat power-off as terminal and halt
the other CPUs. Reject the truncated trial. The corrected kernel
(`terminal`) has the same boot archive as `split`.

A shell used to invoke synchronous output once per printable byte in an
already delivered buffer. Echo each accepted run at once and flush it
before editing or dispatching a line. This is the only change between
`terminal` and `echo`. In the confirmation series hello went from
647 / 654 to 579 / 630 µs. Dynamic went from 963 / 907 to 848 / 949 µs.
Dynamic observations moved between clusters near 750 and 950 µs even
on unchanged controls. The eight-CPU result remains above the earlier
best. Two boots do not identify a stable difference in that distribution.

An independent [command breakdown](intervals.csv) used three and six
vCPUs with ten `run dynamic` and ten `run hello confirmation` commands.
`checked` adds a cursor continuity check to `echo`. Time the echoed
newline, first output byte, final newline and complete prompt on the
host. Subtract the submission delta of adjacent stats commands. These
are observed serial boundaries and include host scheduling effects.

- Hello needed 74 / 70 submissions per ten commands, down from
  280 / 281 on `terminal`. Median end-to-end time fell from 823 / 827
  to 718 / 761 µs.
- Dynamic needed 102 / 102 submissions, down from 204 / 201.
  Time from newline to first output varied from 59 to 164 µs even on
  T4. Output itself occupied 435–449 µs across all builds. Final
  newline to prompt took 51 / 72 µs on `checked` versus 37 / 37 µs on
  T4. Accept this observed cost for retained exits and foreground
  reattachment. Continue to measure service I/O independently in C8.

## Independent SMP check

The [builds](builds.csv) ran on two, four and eight vCPUs with two
reversed orders, nine measurements per boot and a separate diagnostic
boot per topology and build. The 63 accepted boots include the original
T4 and ELF controls. The [history](../../history/stages.csv) calls this
stage `Launch`. Run `python3 scripts/baselines.py --stage Launch --paired prior`
to compare with the previous stage and earlier records.

- [Thread lifetime](mixed/threadlife.csv) medians changed by −1.0%,
  +0.6% and +2.2% against the paired T4 build. The three diagnostic
  boots on `echo` recorded 8,294 / 8,295 / 8,303 process writer
  acquisitions with zero queued writers.
- [Echo and tmpfs](mixed/streams.csv) elapsed ticks rose 1.6%, 0.2%
  and 1.0%. The ELF control already showed +2.0%, +0.7% and +2.2%.
  Neither service sends its requests through init or the manager.
  The gap to earlier best values remains 10.3%, 7.3% and 6.3%.
- [Shared receiver](mixed/workers.csv) throughput changed by −5.7%,
  −13.2% and +2.9%. Each direction reversed between the two orders.
  Four-CPU boot medians ranged from 517,945 to 643,296 requests per
  billion guest TSC ticks. Keep this workload in the combined check.

Stop this experiment here. The production implementation has one exit
stream, one supervision policy and no legacy application loader. The
control builds and detailed logs remain in the local checkpoint.
