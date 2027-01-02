# Building a native C application

The first source interface targets x86-64 xCore. It accepts standard C
and C++ entry points. The [staged plan](../plans/libc.md) tracks the
remaining library and POSIX work. Each application links the native
runtime once. The kernel remains freestanding.

## LLVM runtime inputs

Use stock Clang and LLD. A sysroot supplies target declarations, startup
objects and libraries. It cannot change the OS dependencies already
compiled into a host archive. Build libunwind for stack unwinding and
libc++abi for exception handling and RTTI on the target. libc++ provides
the C++ standard library. Compiler-generated arithmetic may need individual
compiler-rt builtins. These are separate from the compiler executable.

The default build never fetches these sources. For runtime development
choose one explicit preparation command.

```sh
python3 scripts/llvm_sources.py --download
python3 scripts/llvm_sources.py --archive /path/to/llvm-project-23.1.7.src.tar.xz
```

The [preparation script](../../scripts/llvm_sources.py) checks the SHA-256
published with the [LLVM 23.1.7 release](https://github.com/llvm/llvm-project/releases/tag/llvmorg-23.1.7)
before extracting runtime headers, sources and licenses. It stages no
compiler or system packages. Keep `.cache/upstream/` local. The upstream
files are unmodified. Carry the corresponding project `LICENSE.TXT` files
(Apache-2.0 WITH LLVM-exception) and any file-specific notices when
redistributing runtime artifacts. Retain xCore adapters in this tree.

## Build and check

```sh
xmake f -m release
xmake build sysroot
xmake build system
xmake project -k compile_commands build
python3 scripts/check_sysroot.py
XCORE_ACCEL=kvm xmake test system/libc
```

Find headers under `build/release/sysroot/include`. The sibling `lib`
directory contains `crt0.o` and `libc.a`. Use the [hosted targets](../../xmake.lua)
for the stock Clang driver and LLD flags. Keep the compiler resource
headers and libc++ wrappers ahead of the staged C headers. The target
configuration selects the available library features. Headers for hosted
code do not affect kernel flags.

The [C](../../tests/libc/main.c) and [C++](../../tests/libc/main.cpp)
examples run from a separate test volume. The [checker](../../scripts/check_sysroot.py)
uses the actual sample compile commands, removes the source tree include
path, compiles each public header on its own and inspects dependencies.
It also checks startup symbols and both static PIE images for TLS and
unexpected dynamic dependencies.

## Entry and exit

The [user loader](../../user/loader/archive.hpp) supplies a validated
archive name and command tail in the private entry record. The kernel
only sees opaque context bytes. The [CRT](../../user/runtime/runtime.cpp)
owns the real `_start`, establishes TLS and runs module initializers.
The [C entry adapter](../../libc/src/start.cpp) provides `app_main`,
builds writable process-lifetime arguments and calls the `main` symbol.
The x86-64 calling convention permits zero, two or three arguments.
Returning from main and calling `exit` use the same finalization path.
C callbacks share the native registration list and run in reverse order.

- `argv[0]` is the archive name. Spaces and tabs delimit the remaining
  words. The shell has no quoting or environment export yet. The initial
  environment contains a single null pointer. Both vectors are terminated.
- The entry record still carries program headers, image addresses and
  the interpreter context for the native runtime. The CRT owns the
  thread pointer. Each thread has its own zero-initialized `errno`.
- `malloc`, `calloc`, `aligned_alloc`, `realloc` and `free` use
  [the existing allocator](../../user/runtime/heap.cpp). A growth
  failure leaves the old allocation intact. A live slot pins the size
  class used for its capacity. Direct mappings keep their own length.
  Resizing within capacity preserves the allocation. A zero resize
  of a live allocation frees it and returns null as an xCore extension.
- `_Exit` and `_exit` bypass normal cleanup. `abort` triggers an
  abnormal user fault. There is no signal delivery at this stage.

## Source coverage

The published [headers](../../libc/include) define the available
subset. Clang supplies the fundamental types, integer limits and
variadic builtins. The initial archive includes allocation, process
termination, `atexit`, `getenv`, integer absolute value and division,
and the existing memory primitives.

`<string.h>` adds C-locale comparisons and transformations, search, copy,
tokenization, error messages and allocation through `strdup` and
`strndup`. The XSI `strerror_r` returns an error number and leaves `errno` unchanged.
The C23 search macros preserve constness. C++ consumes
the corresponding libc++ overloads. `strtok` keeps its position in
thread-local storage. Use `strtok_r` to interleave parses in one thread.
`<uchar.h>` currently supplies character types and `mbstate_t`. Multibyte
conversion remains separate.

C++ uses the same allocator and
TLS. No Linux startup file, distribution C library or host interpreter
participates in the link.

The [descriptor contract](descriptors.md) describes the current file
and terminal calls. Native asynchronous clients use the same file
protocol without creating a POSIX descriptor.

## Time

Use `clock_gettime(CLOCK_MONOTONIC, ...)` to measure elapsed time.
`nanosleep` uses a monotonic deadline. UTC comes from the
[RTC service](services.md#civil-time) via `time`, `timespec_get` and
`clock_gettime(CLOCK_REALTIME, ...)`. Until a valid sample arrives,
a UTC read fails with `ENODEV`. The current publication covers
nonnegative Unix nanoseconds through `INT64_MAX`. `clock_getres`
describes local counter granularity. The RTC samples whole seconds.

Ordinary applications cannot adjust the clock. `clock_settime`
requires a control grant and otherwise fails with `EPERM`. A successful
adjustment may move UTC in either direction.
