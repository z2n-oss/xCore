# Runtime foundations

## F1. Measuring C++ at the release boundary

The [control](before.csv) is `c45e23c`, with the code of 0.1.0.
Build with Clang and LLVM 23.1.7 in release mode at `-O2`. Use xmake's
own guest and host flag sets. Keep the generated traces outside Git.

```sh
xmake f -m release
xmake build xcore
xmake project -k compile_commands build
python3 scripts/code_cost.py kernel runtime init manager serial tmpfs shell \
    echo probe hello ld-xcore dynamic mkimage > cost.csv
```

[The replay](../../../scripts/code_cost.py) visits 49 translation units,
compiling one at a time. Pass `--details inventory.csv` to keep the names.
Clang zero-granularity time traces give distinct class and function
instantiation details per unit. The control has 25,195 such entries,
11,424 distinct pairs of event kind and description across units.
These include dependencies. A textual match also counts nested uses.
For example, `Pool<` occurs in 2,005 entries with 269 distinct names.
`Registry<` has 28 distinct names, `TaskStorage<` has 12 and
`TaskGuard::gather` has two. `Format<` has 109 and `Text<` has 29.
Inlining, duplicate elimination and section collection matter.

| Control | Class + function events | Emitted | Object text / rodata | Linked text / rodata | Largest frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| Kernel | 8,185 | 400 | 172,981 / 5,594 | 159,092 / 6,970 | 712 |
| Manager | 1,131 | 50 | 45,613 / 1,142 | 49,375 / 1,164 | 1,256 |
| Shell | 1,259 | 31 | 37,600 / 4,263 | 40,543 / 4,394 | 3,256 |
| Serial | 504 | 16 | 9,141 / 112 | 11,919 / 112 | 6,920 |
| Hello | 238 | 6 | 2,430 / 155 | 5,023 / 170 | 520 |
| Host image tool | 7,512 | 62 | 49,392 / 2,163 | 50,051 / 2,183 | 936 |

`llvm-nm` counts defined T, t and W symbols in unstripped objects.
`llvm-size -A` sums the .text, .rodata and .rdata families separately
from other sections. The table uses bytes. Linked images include
dependencies and assembly. The six runtime units appear separately
in the CSV. User ELFs have local symbols stripped. The frame column
uses the largest individual Clang stack-usage record. It excludes
callees. A single trace-enabled compile gives only indicative timing.
In particular, background builds and compiler instrumentation affect
the front-end and total microseconds. Do not use timings as a gate.

The [previous output study](../coordination/integration/diagnostics.md)
and the [current plan](../../plans/foundations.md) set the comparison
criteria. Review ownership before removing static dispatch. Inspect
the actual symbols and live workloads for each change.

## K1. Integer-only boundary

On the same release image, `llvm-objdump -d --no-show-raw-insn` finds
one FNINIT, eight FXSAVE64 and two FXRSTOR64 instruction sites. There
are no x87 data operations, MMX or vector register operands, AVX or
XSAVE-family instructions. The FSGSBASE path has ten read and three
write sites for FS and eight read and two write sites for GS. These
are static sites, including inlined copies.

[CPU setup](../../../kernel/arch/x86_64/platform.cpp) clears OSXSAVE,
enables OSFXSR and OSXMMEXCPT, and admits FSGSBASE only on agreement.
[Base transfer](../../../kernel/arch/x86_64/thread_bases.hpp) reads
actual FS and parked user GS in that mode. Otherwise FS writes use the
MSR and the software value is authoritative. The [save path](../../../kernel/sched/context.hpp)
captures bases, assigned CPU, frame and legacy FP state before ownership
transfer. The [poll return](../../../kernel/sched/scheduler.cpp) can
skip restore only on identity and saved-CPU agreement. VM reentry by
the current owner also preserves live registers. A new thread has
clean storage, x87 control 0x37f and MXCSR 0x1f80. [Fork](../../../kernel/task/process.cpp)
snapshots the running parent's actual registers. Reuse the [migration,
state sentinel and masked-feature tests](../coordination/thread.md).

A fresh probe with the same ELF flags confirms the [header matrix](../coordination/integration/diagnostics.md#library-boundary).
Including libc++ `<span>` reaches `<limits>` through `__fwd/span.h`.
Its long double functions fail under `-mgeneral-regs-only`. The normal
user target accepts it. Keep the writer's borrowed pointer and extent
local to that API. No global substitute for standard views is needed.

## K2. The price of a vector interval

Keep the integer-only kernel. Most aligned warm operations were already
faster with the release REP loops. Clearing an unaligned range and
working on a flushed page can favor SSE2. At [the frame allocator](../../../kernel/vm/frames.cpp),
page copies and zeroing are aligned. Their cache state depends on prior
ownership. None of these observations gives the kernel a reliable way
to identify a beneficial call in advance.

| Aligned operation | Current | SSE2 alone | Scoped SSE2 |
| --- | ---: | ---: | ---: |
| 128 B warm copy | 92 / 118 | 106 / 110 | 192 / 210 |
| 4 KiB warm copy | 152 / 178 | 192 / 200 | 276 / 292 |
| 4 KiB flushed copy | 1,876 / 2,562 | 1,718 / 2,320 | 1,770 / 2,468 |
| 4 KiB warm zero | 156 / 180 | 190 / 196 | 272 / 290 |
| 4 KiB flushed zero | 1,148 / 2,134 | 940 / 1,914 | 990 / 1,932 |
| 64 KiB warm copy | 4,060 / 4,126 | 4,498 / 4,962 | 4,602 / 4,816 |

The [complete table](vectors.csv) reports guest TSC ticks. P50 and
P99 appear above. Each quantile is the median of three boots. The
maximum column keeps the largest observation. Scoped SSE2 wins on
median time in 12 of the 40 cases. Data cover one host. They cannot
predict whole-program throughput or establish a crossover elsewhere.

### Reproduction

In an isolated build of `c45e23c`, run on the bootstrap processor
after `configure(0)` with interrupts masked, before starting peers.
Use q35 KVM, host CPU, two vCPUs, 256 MiB and pin QEMU to CPU 6.
Use the release firmware and archive. The trial volume SHA-256 starts
with `350f9970d4ab`. No test hook ships in the kernel.

- Keep the harness and existing memcpy and memset under the kernel
  flags. Build one separate object with `-msse2 -mno-avx` in place
  of `-mgeneral-regs-only`. Use Clang inline memory builtins for
  blocks of 64 bytes, then 16, then individual bytes. Check the actual
  loads and stores. A rejected draft emitted aligned MOVAPS for a
  misaligned fill and stalled. The measured version uses unaligned
  stores and completes every case.
- Compare current, raw vector and scoped vector operations in rotating
  order. The raw version is an upper bound on the benefit before
  protecting live state. An RAII interval surrounds the entire call
  with FXSAVE64 and FXRSTOR64 into a 16-byte aligned stack area. These
  legacy instructions suffice only for the currently enabled features.
- Test disjoint page-aligned buffers and offsets of 3 source bytes
  and 1 destination byte. Use the five lengths in the CSV. Prepare
  the destination before each call. For flushed cases invalidate
  the involved lines with CLFLUSH. Run nine warm-ups then 201 samples.
  Read TSC with MFENCE, LFENCE, RDTSC and LFENCE at both boundaries.
  Include the final store fence. Exclude preparation and validation.
- Check both canaries and every byte after each operation. Seed x87,
  MXCSR and all 16 XMM registers. Compare the first 416 bytes of
  initialized save areas before and after every protected operation.
  Raw SIMD is only a timing control. A deployable implementation would
  also need a bounded no-fault interval with scheduling excluded. Even
  this more favorable setup does not justify adding one.

## Hosted floating conversion

[The optional LLVM build](../../specs/libc.md#hosted-c26) uses the
unmodified LLVM libc binary64 conversion tables and a separate wide
conversion path. In a host check under AddressSanitizer and UBSan,
45,292 finite conversions matched host `snprintf` byte-for-byte across
four rounding modes, signed zero, subnormals, boundary exponents,
x87 long double and varied precision. The [guest test](../../../tests/libc/floats.c)
checks the native rounding environment and C integration under KVM.

We also tried sending every binary64 value through the portable long
double path. Each variant used the same deterministic input and yielded
the same checksum. These are single host timings in ns per conversion,
useful for a size decision only.

| Input | Finite values | LLVM binary64 tables | Wide arithmetic |
| --- | ---: | ---: | ---: |
| Fixed thousandths, six decimals | 25,000 | 285 | 500 |
| Finite values from raw bits, six decimals | 24,982 | 681 | 18,579 |
| Same raw bits, precision cycling from 0 through 39 | 24,982 | 614 | 18,731 |

The wide implementation reduced the linked host text and read-only data
from 115,601 to 9,729 bytes. Its cost grew substantially on the two broad
distributions. Keep the upstream tables in the optional runtime. The
offline build incurs none of this storage. No workload-dependent selection
or runtime threshold is needed.
