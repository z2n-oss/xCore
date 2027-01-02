# xCore Boot Protocol (XCBP)

## Scope

XCBP v3 is a one-way handoff to a freestanding x86-64 kernel. The adapter
selects the first user executable and supplies its exact extent inside an
immutable payload. The kernel can start that process without a directory
parser or a configured file name. The wire layout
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
  Place the record, inventory, startup PML4, kernel, payload and ACPI
  data below 4 GiB. The AP trampoline needs a page below 1 MiB. Exclude
  all of these and every page of the active table hierarchy from usable RAM.
  The kernel may allocate its own supervisor root anywhere in usable RAM.

## Record

| Offset | Field | Contract |
| ---: | --- | --- |
| 0 | magic, u64 | ASCII XCBP followed by four zero bytes |
| 8 | major, minor, u16 each | Major 3. Additive minor updates keep the prefix and its semantics. |
| 12 | bytes, u32 | Header length in bytes, at least 112 and at most 4096 |
| 16 | page_table, u64 | Physical PML4 address |
| 24 | trampoline, u64 | Reserved nonzero page below 1 MiB |
| 32 | rsdp, u64 | Physical ACPI 2.0+ root pointer |
| 40 | kernel, two u64 | Physical base and page-rounded byte count, at most 64 MiB |
| 56 | payload, two u64 | Page-aligned physical base and nonzero whole-page byte count |
| 72 | root, two u64 | Page-aligned physical base and exact byte count of the first user executable |
| 88 | count, u32 | Nonzero number of free ranges in the inventory |
| 92 | reserved, u32 | Producers write zero |
| 96 | inventory, two u64 | Physical base and reserved byte count of a page-aligned, page-rounded buffer |

The entire nonempty `root` range must lie within `payload`. It can begin
at the payload base and may end partway through the last page. Reserve
the payload once for the life of the boot. The root borrows its bytes
from that reservation. Padding after the root is outside the ELF file.

The inventory starts with `count` consecutive 16-byte records. Each is a
pair of u64 values giving a physical start and byte count. Ranges must be
page-aligned, nonempty, ascending and disjoint, at or above 1 MiB. The
complete list must fit in the reserved buffer. Ignore padding after the
last entry. Validate the header and inventory extent before reading entries.

Reject unknown major versions, truncation and inconsistent ranges before
allocating memory. A loader is trusted to supply the mappings, backing memory
and correct classification of reserved pages. Validation cannot establish
these facts from a pointer alone.

## First user executable

The [root reader](../../include/xc/elf/root.hpp) accepts a static,
little-endian x86-64 ELF64 `ET_EXEC`. It checks the header and program
table against the exact file length. `PT_INTERP` and `PT_DYNAMIC` are
forbidden. Only `PT_LOAD` contributes mappings.

Nonempty load segments must occupy disjoint pages in ascending order
from 4 KiB up to the exclusive user limit of 2⁴⁷ bytes. A segment may
start inside a page. The file offset and virtual address must agree
modulo the greater of 4 KiB and the segment alignment. An alignment
above one must be a power of two. Every segment must be readable.
Reject simultaneous write and execute access. The file bytes must fit
both the executable and the declared memory extent. Zero-fill the
remainder. The entry point must lie in file-backed executable code.

The root runs at its linked addresses. Its runtime handles its TLS
metadata. User space handles ordinary program loading, relocation,
interpreter selection and [dynamic linking](runtime.md#executables-and-threads).

## Boot archive

The UEFI adapter and the initial user process share the
[XCA2 archive format](../../include/xc/boot/archive.hpp) for the payload.
XCA2 is independent of the XCBP revision. Rebuild the adapter, kernel,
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

The UEFI adapter validates the whole directory, resolves the configured
`init` name and rejects a missing or empty executable. It passes the
selected file's physical address and byte length in `root`.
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
root selection, malformed ELF segments, truncated payloads, padded
and unordered firmware descriptors and RAM above 4 GiB.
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
boot archive as a memory range. The kernel has no FAT dependency. The
[volatile owner](tmpfs.md) exposes the archive under `/boot`. The ordinary
[system disk](ext2.md) adds an unused MSR and a persistent ext2 root
outside the firmware partition.

## Single-file boot

The second artifact, `xcore.efi`, links the same adapter and XCBP path with
embedded resources. The `.xcore` section holds the native ELF64 kernel,
`.xar` holds the boot archive and `.config` selects the initial process.
The adapter references these resources directly and opens no external files.
Secure Boot signing and TPM measurements are outside this delivery.

`xmake run efi` presents just this file as `EFI/BOOT/BOOTX64.EFI` on a
temporary FAT32 volume for diskless tests. In an ordinary manual session
both launchers refresh the ESP of the same [system disk](../guide.md).
The `image` target uses the separate files. Check the section table with
`llvm-readobj --file-headers --sections build/debug/xcore.efi`.
