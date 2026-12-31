# xCore Boot Protocol (XCBP)

## Scope

XCBP is a one-way handoff to a freestanding x86-64 kernel. The wire layout
is [defined and size-checked in C++](../../include/xc/boot/protocol.hpp). It contains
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
- The supervisor direct map starts at `0xffff800000000000`. Map the first
  4 GiB and every usable RAM range writable and non-executable. The direct
  window covers PML4 entries 256 through 508. Usable ranges must end at or
  below the exclusive physical limit of 126.5 TiB. Leave entries 509 and
  510 empty for kernel objects and frame metadata. Entry 511 holds the kernel.
- Map the first 4 GiB temporarily at identity addresses for AP startup.
  The adapter may also identity map its final transition instructions.
  Process page tables must exclude these identity mappings.
- The adapter reserves the boot record in a zero-initialized 4 KiB page.
  Place the record, inventory, startup PML4, kernel, boot module and ACPI
  data below 4 GiB. The AP trampoline needs a page below 1 MiB. Exclude
  all of these and every page of the active table hierarchy from usable RAM.
  The kernel may allocate its own supervisor root anywhere in usable RAM.

## Record

| Offset | Field | Contract |
| ---: | --- | --- |
| 0 | magic, u64 | ASCII XCBP followed by four zero bytes |
| 8 | major, minor, u16 each | Major 2. Additive minor updates keep the prefix and its semantics. |
| 12 | bytes, u32 | Header length in bytes, at least 128 and at most 4096 |
| 16 | page_table, u64 | Physical PML4 address |
| 24 | trampoline, u64 | Reserved nonzero page below 1 MiB |
| 32 | rsdp, u64 | Physical ACPI 2.0+ root pointer |
| 40 | kernel, two u64 | Physical base and page-rounded byte count, at most 64 MiB |
| 56 | archive, two u64 | Physical base and page-rounded byte count of the read-only boot module |
| 72 | init, 32 bytes | Nonempty NUL-terminated name of the initial image |
| 104 | count, u32 | Nonzero number of free ranges in the inventory |
| 108 | reserved, u32 | Producers write zero |
| 112 | inventory, two u64 | Physical base and reserved byte count of a page-aligned, page-rounded buffer |

The inventory starts with `count` consecutive 16-byte records. Each is a
pair of u64 values giving a physical start and byte count. Ranges must be
page-aligned, nonempty, ascending and disjoint, at or above 1 MiB. The
complete list must fit in the reserved buffer. Ignore padding after the
last entry. Validate the header and inventory extent before reading entries.

Reject unknown major versions, truncation and inconsistent ranges before
allocating memory. A loader is trusted to supply the mappings, backing memory
and correct classification of reserved pages. Validation cannot establish
these facts from a pointer alone.

## Boot archive

The [archive](../../include/xc/boot/archive.hpp) is a separate read-only
module. XCA2 is independent of the XCBP revision. Regenerate the kernel,
user programs and archive together.

| Offset | Field |
| --- | --- |
| 0 | Four ASCII bytes `XCA2` |
| 4 | Nonzero little-endian u32 entry count |
| 8 | One 48-byte record per entry |

Each record contains a 32-byte NUL-terminated name, a little-endian u64
byte offset from the start of the archive and a little-endian u64 length.
Names must be nonempty, unique and sorted in unsigned byte order. A name
cannot contain a slash or equal `.` or `..`. An image ID is its zero-based
position in this directory. It is valid only in the containing archive.
The manifest stores names and resolves them after packing.

The directory can span any number of pages that fit the module. Payloads
follow in directory order, each starting on a 4 KiB boundary after all
records and after the preceding payload. Empty files may share an offset.
The module ends at the first page boundary at or after the last byte.
UEFI rejects a partial last page. Both firmware paths use the same bytes.

The kernel checks the immutable directory once before launching init.
Consumers validate the declared extent before indexing and check the
names and payload bounds they access. File lookup uses binary search.
The interpreter reserves demand-paged scratch space for possible file
IDs. Only reachable ELF modules appear in the sealed process metadata.

## Adapters and checks

The [UEFI adapter](../../boot/uefi/main.cpp) opens `\XCORE.CFG` on its own
volume, reads the configured kernel and archive, allocates the tables and
departs boot services. It accepts only conventional, unallocated RAM for
the free list. It grows the inventory buffer to fit the firmware map, reads
each descriptor at the firmware-provided stride and compacts the list in
place. It maps high RAM using 2 MiB leaves, then obtains a fresh map key
after any page-table allocations. An alternative boot source such as
Multiboot2 would translate its modules and memory tags into the same record
and establish the CPU state.

Run `xmake test contracts/boot` for host-side input checks, including
padded and unordered firmware descriptors and RAM above 4 GiB.
`XCORE_ACCEL=kvm xmake test system/ram` boots a 5 GiB guest, checks that
the supervisor root resides in high RAM and verifies demand-zero mapping,
frame recovery, sparse mappings and copy-on-write.

## Firmware media

The [host packaging tool](../../tools/image.cpp) writes a FAT32 volume for
OVMF. The volume has 512-byte sectors, one sector per cluster, 32 reserved
sectors, two allocation tables and a root at cluster 2. It stores a backup
boot record and FSInfo. The host can leave the unused tail sparse. See the
[Microsoft FAT specification](https://www.pcjs.org/documents/papers/microsoft/MS_FAT_OVERVIEW_103-2000-12-06.pdf)
for the on-disk fields.

Firmware reads this volume before handing off control. XCBP conveys the
boot archive as a memory range. The running kernel and file service have no
FAT dependency. The file service exposes the archive under /boot and keeps
writable files in tmpfs for the current boot.

## Single-file boot

The second artifact, `xcore.efi`, links the same adapter and XCBP path with
embedded resources. The `.xcore` section holds the native ELF64 kernel,
`.xar` holds the boot archive and `.config` selects the initial process.
The adapter references these resources directly and opens no external files.
Secure Boot signing and TPM measurements are outside this delivery.

`xmake run efi` presents just this file as `EFI/BOOT/BOOTX64.EFI` on a
read-only temporary FAT32 volume. `xmake run image` exercises the separate-file
FAT32 volume. Check the section table with
`llvm-readobj --file-headers --sections build/debug/xcore.efi`.
