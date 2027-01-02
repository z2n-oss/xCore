# First boot

This guide takes you from a checkout to a running xCore shell. Commands in
`sh` blocks run on the host. Commands after `xcore>` run inside the guest.

## Prepare the host

Use x86-64 Linux with a C++26 host standard library and the following tools.
The package names in the right column apply to Arch Linux.

| Purpose | Tools | Arch packages |
| --- | --- | --- |
| Build | xmake 3.x, Clang, libc++ headers, LLD, LLVM and Python 3 | `xmake clang libc++ lld llvm python` |
| Run | QEMU for x86-64 and UEFI firmware | `qemu-base edk2-ovmf` |
| Check style | clang-format and clang-tidy | `clang` |

The first build of the identity service or its contracts fetches the
[Monocypher 4.0.3](https://monocypher.org/download/) source archive
and verifies its SHA-512 digest. For an offline build, put the original
archive at `.cache/upstream/monocypher-4.0.3.tar.gz` first and run
`python3 scripts/monocypher.py`. A mismatched archive stops the build.
Only its unmodified C file and header enter the build. See [NOTICE](../NOTICE).

The default build uses xmake, C++26, C and assembly. QEMU uses a
serial terminal, 256 MiB of guest RAM, two virtual CPUs and a q35 machine.
The default firmware path is `/usr/share/edk2/x64/OVMF.4m.fd`. If your
distribution stores a compatible OVMF image elsewhere, set the path first.

```sh
export XCORE_OVMF=/path/to/OVMF.fd
```

## Build and run

From the repository root, run the following commands.

```sh
xmake
xmake run image
```

The first build also compiles the host packaging tool. Firmware messages
appear on the terminal. When the shell is ready it shows a banner and the
`xcore>` prompt. Type `help` for a short command list.

| Command | Artifact under `build/debug/` | How it boots |
| --- | --- | --- |
| `xmake run image` | `xcore.img` | A read-only FAT32 firmware volume holds the UEFI adapter, configuration, kernel and archive as separate files. |
| `xmake run efi` | `xcore.efi` | A single EFI application embeds the kernel, archive and configuration. QEMU exposes it at the UEFI fallback path on a temporary FAT32 volume. |

Firmware loads the boot archive into memory. At runtime the volatile
root serves `/tmp` and exposes that archive at `/boot`. The two launch
commands share a separate writable [data volume](specs/fat32.md).
It lives at `.xcore/data.img` outside the build tree. The launcher creates
a new sparse 64 MiB disk only when the default file is missing. Firmware
state lives in a private flash snapshot so OVMF cannot use the data
volume for its variable store.

Both paths use the [same handoff to the kernel](specs/boot.md). The EFI
file uses xCore's own section names. Use `xmake build image` or
`xmake build efi` to build just one format.

The default accelerator is `auto`. The launcher checks whether it can open
`/dev/kvm` for reading and writing, and selects KVM with the host CPU model
when available. Otherwise it uses multi-threaded TCG with the max CPU model.
Use `XCORE_CPUS` to set the count. The xAPIC adapter accepts 2 through
255 CPUs when all physical APIC IDs are below 255. Firmware, available
memory and the host can further constrain a particular configuration.
KVM tests exercise the first two CPU words with 65 virtual CPUs.

```sh
XCORE_ACCEL=kvm XCORE_CPUS=4 xmake run image
XCORE_ACCEL=tcg xmake run efi
```

To use an optimized build, run `xmake f -m release` followed by `xmake`.
The artifacts move to `build/release/`. Release user programs and shared
libraries omit static symbol tables to keep the resident archive small.
The kernel retains its symbols. Use `xmake f -m debug` and rebuild for
source-level debugging.

## Take a tour

### Files and recovery

The prompt is available as soon as the serial driver and shell are ready.
If a file command reports `service disconnected`, use `svc status tmpfs`
and `svc start tmpfs`. To check both services after recovery, start echo
with `svc start echo`, then run `svc start boot-check`. A successful probe
reports `complete  last=success`. See the [recovery console](specs/services.md#recovery-console)
for manual startup options.

```text
xcore> cat /boot/welcome.txt
Welcome to xCore by Z2N Open Source.
Run 'hello world' to start a native program.
Files under /boot come from the image. Files in /tmp live for this boot.
See /boot/NOTICE and /boot/LICENSE for attribution and license terms.
xcore> mkdir /tmp/demo
xcore> cd /tmp/demo
xcore> write log first
xcore> append log -second
xcore> ls
log  12 bytes
xcore> cat log
first-second
xcore> crash tmpfs
tmpfs disconnected, replacement ready
xcore> cat log
first-second
xcore> rm log
xcore> cd ..
xcore> rmdir demo
```

The file service owns a directory tree in RAM. Init keeps a handle
to that memory across service failures. Rebooting starts a fresh tree.
Files under `/boot` are read-only. Use `touch` to create an empty file and
`pwd` to show the current directory. The shell accepts plain ASCII and splits
commands at spaces. It has no pipelines, quoting or redirection.

### Save a file across reboots

Wait for `svc status fat32` to show `running` and try

```text
xcore> mkdir /data/notes
xcore> write "/data/notes/first note" hello
xcore> mv "/data/notes/first note" /data/notes/greeting
xcore> sync
xcore> shutdown
```

Boot either image again and run `cat /data/notes/greeting`. The file
survives. Files in `/tmp` disappear. Use `sync` before removing power.
A dirty but structurally readable volume mounts read-only. Preserve
the image for offline recovery if a mount fails or refuses writes.

Use `XCORE_DATA=none xmake run image` for a diskless boot, or
`XCORE_DATA=/path/to/data.img xmake run efi` to select an existing
writable image you set aside for xCore. Never share it between guests.
Tests use private volumes and ignore this setting. If DMA translation or
interrupt remapping is unavailable, the driver stays inactive and the
shell and tmpfs still work.

### Processes and diagnostics

| Guest command | What to expect |
| --- | --- |
| `clock`, `clock set 1893456000`, `clock sync` | Show UTC, set the software clock to 2030-01-01 or sample the RTC again |
| `svc` or `svc status tmpfs` | Check service state, last exit, retry and forced-stop counters |
| `svc stop echo`, `svc start echo` or `svc restart tmpfs` | Manage services from the console |
| `svc start sample`, `svc status sample`, `svc stop sample` | Run and observe a [periodic job](specs/services.md) |
| `ps` | Process IDs, roles and service restart counts |
| `hello Alice` or `run hello Alice` | A standalone executable prints a greeting, process ID and CPU |
| `spin` followed by Ctrl+C | Stop that foreground process and return to the prompt. Input typed while it ran stays queued. |
| `fg` | Reattach to a foreground job after an extended manager outage. The shell remembers the job and never replays its launch. |
| `bg spin` | A CPU-bound background process prints its assigned PID through the shell |
| `kill 12` | Stops application PID 12. Use the PID from your own session. |
| `fault page` | A test process touches the null page. The shell reports vector 14 and stays usable. |
| `crash serial revoke` | The driver closes its I/O lease while a peer on another CPU reads the UART. `svc status serial` should show a replacement with `last=fault vector=13`. |
| `crash manager` | Init replaces the manager. Check `ps` before and after to see the same shell, drivers and applications. Use `svc status NAME` to inspect an interrupted operation. |
| `crash serial`, `crash echo` or `crash shell` | The supervisor replaces one service. A new shell starts in the root directory. |
| `stats` | CPU timer counts, scheduling, memory, capabilities, IPC and COW counters |
| `selftest`, `vmtest`, `forktest` | IPC and access checks, memory checks, process duplication and collection |
| `dynamic` | Loads two shared libraries and checks TLS and C++ initialization and cleanup |
| `smp stress` or `bench` | Parallel user work or IPC and scheduling measurements |
| `parallel handles`, `parallel siblings`, `channels grants` | Compare handle churn in separate processes and a shared process, or measure cross-CPU read-only grants. See the [benchmark guide](benchmarks/README.md#memory-handles-and-grants). |
| `channels fanin`, `channels fanin grants` | Pin one server to CPU 0. Every other CPU runs a client with four requests in flight. |
| `shutdown` | Powers off the guest and returns to the host terminal |

## Troubleshooting

- **Missing firmware.** Check `XCORE_OVMF` in the same shell used to start xmake.
- **KVM initialization failed.** Verify that the current environment exposes
  `/dev/kvm`. A container or sandbox may hide the device. Use
  `XCORE_ACCEL=tcg` to run with software emulation.
- **No prompt.** Check the emulator terminal for firmware messages and
  `build/debug/image.log` or `build/debug/efi.log` for the kernel debug port.
  The serial driver starts in user space after the kernel has initialized the CPUs.
- **A program cannot load.** Run `ls /boot` to check the image contents.
  Programs are native xCore ELF64 files. The current [runtime](specs/runtime.md)
  implements a specific x86-64 ABI and relocation set.

Continue with the [architecture tour](architecture.md) or the
[verification guide](verification.md).
