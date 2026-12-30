# xCore Boot Protocol (XCBP)

## Scope

XCBP is a one-way handoff to a freestanding x86-64 kernel. The wire layout
is [defined and size-checked in C++](../../include/xc/boot.hpp). It contains
little-endian integers with natural alignment. No firmware types, callbacks
or C++ ownership conventions cross this boundary.

## Machine state

The bootstrap processor enters the ELF64 entry point in 64-bit ring 0 with
interrupts and direction flag clear, four-level paging, NX enabled, supervisor
write protection and no global TLB entries. RDI points to the boot record via
the direct map. The entry stub installs its own stack before the first call.
The other processors must be available for INIT/SIPI startup.

- The kernel is a static x86-64 ELF at `0xffffffff80000000`. A load segment
  starts on a page boundary. Load segments are sorted, disjoint and readable.
  Zero the memory following file contents in each segment. Only executable
  bytes in the file may contain the entry. Reject writable executable pages.
- Map the first 4 GiB at `0xffff800000000000` for supervisor access with NX.
  Map the same physical range temporarily at identity addresses for startup.
  Process page tables must exclude the low identity mapping.
- All physical pointers fit below 4 GiB. The boot record occupies a reserved,
  zero-initialized 4 KiB page. Reserve the active table hierarchy, kernel,
  boot module, AP trampoline and ACPI data outside the usable list.

## Record

| Offset | Field | Contract |
| ---: | --- | --- |
| 0 | magic, u64 | ASCII XCBP followed by four zero bytes |
| 8 | major, minor, u16 each | Major 1. Additive minor updates keep the prefix and its semantics. |
| 12 | bytes, u32 | Covers the last included range and fits one page |
| 16 | page_table, u64 | Physical PML4 address |
| 24 | trampoline, u64 | Reserved nonzero page below 1 MiB |
| 32 | rsdp, u64 | Physical ACPI 2.0+ root pointer |
| 40 | kernel, two u64 | Physical base and page-rounded byte count, at most 64 MiB |
| 56 | archive, two u64 | Physical base and page-rounded byte count of the read-only boot module |
| 72 | init, 32 bytes | Nonempty NUL-terminated name of the initial image |
| 104 | count, u32 | Between 1 and 240 free ranges |
| 108 | reserved, u32 | Producers write zero |
| 112 | usable, pairs of u64 | Physical start and byte count, page-aligned, nonempty, ascending and disjoint, at or above 1 MiB |

Reject unknown major versions, truncation and inconsistent ranges before
allocating memory. A loader is trusted to supply the mappings, backing memory
and correct classification of reserved pages. Validation cannot establish
these facts from a pointer alone.

The [archive](../../include/xc/archive.hpp) starts with the four bytes XCAR,
a u32 count and up to 64 records. A record has a 32-byte terminated name,
u64 byte offset and u64 file length. Contents start on separate 4 KiB
boundaries after the header. The offset is relative to the archive.

## Adapters and checks

The [UEFI adapter](../../boot/uefi/main.cpp) opens `\XCORE.CFG` on its own
volume, reads the configured kernel and archive, allocates the tables and
departs boot services. It accepts only conventional, unallocated RAM for
the free list. It ignores the firmware descriptor padding using the returned
stride. An alternative boot source such as Multiboot2 would translate its
modules and memory tags into the same record and establish the CPU state.

Run `xmake test contracts/boot` for host-side input checks. Boot the generated
image to check actual firmware, page tables and the entry stub together.

## Single-file boot

The second artifact, `xcore.efi`, links the same adapter and XCBP path with
embedded resources. The [UAPI.5 UKI layout](https://uapi-group.org/specifications/specs/unified_kernel_image/)
uses a required `.linux` section for identification. xCore follows this PE
layout with its own payload semantics. The section contains the native xCore
ELF64 image. The `.initrd` section holds XCAR, `.cmdline` selects the initial
process and `.osrel` identifies xCore. This is a standalone EFI application.
The stub directly references the linked resources and opens no external files.
Linux-specific payload parsing, TPM measurements and Secure Boot signing are
outside the current profile.

`xmake run uki` presents just this file as `EFI/BOOT/BOOTX64.EFI` on a
read-only virtual FAT drive. `xmake run image` exercises the separate-file
FAT16 volume. Check the section table with
`llvm-readobj --file-headers --sections build/debug/xcore.efi`.
