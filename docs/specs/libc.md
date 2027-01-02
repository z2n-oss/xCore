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

## Hosted C++26

After preparing the release archive, run the following commands.

```sh
xmake f -m release --llvm_runtimes=y
xmake build sysroot
xmake build system
xmake project -k compile_commands build
python3 scripts/check_sysroot.py
XCORE_ACCEL=kvm xmake test -j1 system/libc system/loader
```

The result is `build/release/sysroot-llvm`. It contains the target
libc, libc++, libc++abi, libunwind, selected compiler-rt builtins,
startup objects, headers and upstream licenses under `share/licenses/llvm`.
Disable the option to return to the smaller offline sysroot. The two
trees are independent. Neither configuration installs tools on the host.

- Follow `hosted_program` in [xmake](../../xmake.lua). Use the target
  headers, `__XC_LLVM_RUNTIMES`, exception tables, RTTI and a linker
  generated unwind index. Compile a shared object as PIC with its own
  hidden identity from `crtbegin.o`. The executable supplies a single
  exception runtime. The interpreter publishes module load addresses
  and bounded program header views for `dl_iterate_phdr`.
- The [hosted sample](../../tests/libc/hosted.cpp) covers standard
  containers, strings, ranges, formatting and 128-bit arithmetic.
  [Thread tests](threads.md) use the upstream libc++ implementation.
  The [exception sample](../../tests/libc/exceptions.cpp) exercises
  RTTI, stack cleanup, handler retry and `std::bad_alloc`. The
  [DSO test](../../tests/libc/cross.cpp) throws across both sides of
  a dynamic link.
- C++ allocation uses the same native heap as C. A rejected reservation
  can throw. An out-of-memory fault while touching an already reserved
  page may still terminate the process. Freestanding services and
  the offline bootstrap build retain their no-exception contracts.
- This is a [tested subset](../plans/hosted-audit.md). Do not unwind
  through the C ABI or native frames built without unwind support.
  Dynamic unload, complete locale, wide-character I/O, iostreams and
  filesystem support remain open. Header availability alone does not
  establish a usable link or runtime.

## Build and check the offline sysroot

```sh
xmake f -m release --llvm_runtimes=n
xmake build sysroot
xmake build system
xmake project -k compile_commands build
python3 scripts/check_sysroot.py
XCORE_ACCEL=kvm xmake test system/libc
```

Find headers under `build/release/sysroot/include`. The sibling `lib`
directory contains `crt0.o`, `crtbegin.o` and `libc.a`. Use the [hosted targets](../../xmake.lua)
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
archive name, command tail and physical directory in the [private entry record](runtime.md). The kernel
only sees opaque context bytes. The [CRT](../../user/runtime/runtime.cpp)
owns the real `_start`, establishes TLS and runs module initializers.
The [C entry adapter](../../libc/src/start.cpp) provides `app_main`,
builds writable process-lifetime arguments and calls the `main` symbol.
The x86-64 calling convention permits zero, two or three arguments.
Returning from main and calling `exit` use the same finalization path.
C callbacks share the native registration list and run in reverse order.

- `argv[0]` is the archive name. Spaces and tabs delimit the remaining
  words. The C adapter does not parse the recovery tools' quote syntax.
  The initial environment contains a single null pointer. Both vectors are terminated.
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

## Process environment

`environ` names the current null-terminated vector. The `envp` argument
passed to `main` only describes the initial environment. [The environment
test](../../tests/libc/environment.c) illustrates the ownership rules.

- `getenv` reads the live vector without allocating. Treat its return
  value as borrowed and read-only. Copy it before changing the environment.
- `setenv` copies the name and value. A zero overwrite flag preserves an
  existing entry. `unsetenv` removes all matches. Missing names succeed.
- `putenv` borrows the caller's writable `name=value` string. Its edits
  are visible until replacement or removal. Keep that storage alive.
  A bare name, an empty name or an equals sign in a separate name fails
  with `EINVAL`. Use `unsetenv` for deletion.
- A failed allocation leaves the old vector and bindings intact and
  sets `ENOMEM`. The xCore extension `clearenv` releases libc's storage
  in one pass and publishes a non-null empty vector.

Concurrent readers may share the environment. Exclude all other users,
including readers and `fork_process`, when changing a binding, editing a
borrowed string or replacing `environ`. Replace the entire vector if
needed. Avoid editing individual pointers. The next mutation can replace
the vector again. Fork inherits the ordinary private mappings through
copy-on-write. Applications control the lifetime and sharing of any
buffers they supply.

## Source coverage

The published [headers](../../libc/include) define the available
subset. Clang supplies the fundamental types, integer limits and
variadic builtins. The initial archive includes allocation, process
termination, `atexit`, `getenv`, integer absolute value and division,
and the existing memory primitives. See the [stream and conversion
guide](libc-io.md) for the supported `printf` formats, stdio and
UTC calendar operations.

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

## Locale and byte comparisons

[`<locale.h>`](../../libc/include/locale.h) provides the single C locale.
`setlocale` accepts `"C"` and `"POSIX"` and returns the canonical name
`"C"`. A null name queries the current selection. An empty name applies
the [POSIX environment precedence](https://man.archlinux.org/man/setlocale.3p.en).
A nonempty `LC_ALL` wins, followed by the category variable, `LANG`,
then the C default. If any selected category is unsupported, the call
returns null and preserves the previous selection. The
[locale check](../../tests/libc/locale.c) covers these cases.

Treat the name and the result of `localeconv()` as borrowed, read-only
data. The decimal point is `.`. There is no grouping or currency format.
[`<strings.h>`](../../libc/include/strings.h) adds `strcasecmp`,
`strncasecmp` and `ffs`. The comparisons fold ASCII case and compare
unsigned bytes. The C locale interface is independent of C++ locale
facets.

## Nonlocal jumps

[`<setjmp.h>`](../../libc/include/setjmp.h) supports
[C nonlocal jumps](https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3096.pdf#page=301).
Use a live destination in the same thread. `longjmp` resumes that
`setjmp` with the supplied value, converting zero to one. The
[floating-point environment](https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3096.pdf#page=302)
retains its state from the call to `longjmp`. No signal mask is saved.

After a jump, local variables in the destination function that changed
since `setjmp` have indeterminate values unless they are volatile. See
the [nested jump check](../../tests/libc/jump.c). Avoid jumps across
C++ objects requiring nontrivial destruction. Use normal unwinding
for those scopes.

## Search and sorting

Use `qsort` and `bsearch` from [stdlib.h](../../libc/include/stdlib.h)
with an ordinary C comparison function. [Heapsort](../../libc/src/search.cpp)
compares records in the supplied array and needs no auxiliary allocation
or recursion. It does not guarantee stable ordering. The C23 search
interface preserves the const qualification of the input.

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
