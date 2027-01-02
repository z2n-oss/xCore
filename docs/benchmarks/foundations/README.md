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
