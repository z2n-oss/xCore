<div align="center">

<img src="docs/assets/xcore.svg" width="100%" alt="xCore by Z2N Open Source">

**A C++26 microkernel operating system for x86-64**

[0.2.0 release notes](CHANGELOG.md#020---2027-01-02) · [Apache 2.0](LICENSE)

[First boot](docs/guide.md) · [Architecture](docs/architecture.md) · [Tests and results](docs/verification.md) · [Documentation](docs/README.md)

</div>

xCore boots into a serial console in headless QEMU. Log in, run a
[native C++ command](docs/specs/coreutils.md) and save a file on ext2.
The shell, drivers and file services run in separate processes.
You can crash a file service, watch its supervisor replace it and read
back a file you just wrote.

## Boot in a terminal

On x86-64 Linux, install xmake 3.x, Clang, LLVM, libc++ headers, LLD, Python 3, e2fsprogs,
util-linux, QEMU for x86-64 and OVMF. The [setup guide](docs/guide.md) includes the Arch Linux package names
and the firmware override.

```sh
xmake f -m release
xmake
xmake run image
```

Wait for `xcore>`. The launcher selects KVM when it can open `/dev/kvm`
and uses multi-threaded TCG otherwise. Run `xmake run efi` to boot the
standalone EFI application. Both launchers share one GPT disk at
`.xcore/system.img`. The first build verifies and stages a pinned
[Monocypher](https://monocypher.org/) source archive under `.cache/upstream`.

The recovery prompt can appear before the disk is ready. Check
`svc status identity` and wait for `running`. Use `accounts` to check
setup. On a fresh disk, run `enroll alice`.
Choose a password of 15 to 128 printable ASCII characters at the
hidden prompts. Use `login alice` on later boots. Keep private files
in `/home/alice` and run `sync` to checkpoint the ext2 root.
Use `XCORE_DISK=none` for a disposable diskless session.

## Try a service restart

```text
xcore> write /tmp/note hello
xcore> crash manager
manager disconnected, replacement ready
xcore> crash tmpfs
tmpfs disconnected, replacement ready
xcore> cat /tmp/note
hello
```

Try `ps` before and after each crash. Replacing the manager leaves the
shell, drivers, applications and file service running. Replacing tmpfs
preserves acknowledged writes until reboot. Run `svc status tmpfs` to
inspect its restart history.

Use `dynamic` to run a program with shared libraries and `smp stress`
to exercise the scheduler. Type `shutdown` to exit QEMU.

## Explore the design

| Start here | What to look for |
| --- | --- |
| [Microkernel](kernel/) | Per-process address spaces, demand paging, copy-on-write fork and preemptive SMP scheduling |
| [IPC](include/xc/events.hpp) | Per-thread submission and completion rings with capability checks and one-shot replies |
| [User services](docs/specs/services.md) | Manifest, readiness, recovery, one-shot jobs and periodic tasks |
| [Native Coreutils](docs/specs/coreutils.md) | Independent C++26 programs for files, copying, links and sessions |
| [System storage](docs/specs/ext2.md) | A GPT system disk, Unix permissions and [local accounts](docs/specs/identity.md) |
| [Native runtime](docs/specs/runtime.md) | Threads, TLS, scoped coroutines, static PIE and a user-space ELF interpreter |
| [Process construction](docs/plans/construction.md) | A static root, user-space ELF loading and an atomic launch transaction |
| [Boot protocol](docs/specs/boot.md) | Two UEFI image formats and one versioned kernel handoff |

## Check a change

```sh
xmake test
xmake lint
```

The tests exercise host contracts and real serial sessions. Lint runs
clang-format and clang-tidy. See the [verification guide](docs/verification.md)
for individual checks and performance measurements.

## Project status

xCore is in early development. The native ABI can change. The current target
is QEMU q35 with UEFI. KVM tests include 2, 4 and 8 virtual CPUs and
[boundary cases at 9 and 65](docs/verification.md). The [release comparison](docs/benchmarks/coordination/integration/README.md#release-comparison)
records remaining throughput and latency costs. The [libc plan](docs/plans/libc.md)
and [Unix application roadmap](docs/plans/users-and-shell.md) track
source compatibility, users and shells. Networking, graphics and physical
hardware support remain future work.

[Z2N Open Source](https://github.com/z2n-oss) publishes xCore under the
[Apache License 2.0](LICENSE). See [NOTICE](NOTICE) for attribution.

---

**For coding agents** · [Repository instructions](AGENTS.md) · [Implementation log and handoff](docs/plans/xcore.md)
