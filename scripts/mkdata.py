"""Create a fresh, sparse, unpartitioned FAT32 data volume for xCore."""

import argparse
import os
from pathlib import Path
import struct
import tempfile


SECTOR = 512
TOTAL = 64 * 1024 * 1024 // SECTOR
RESERVED = 32
# One sector per cluster. Each FAT sector holds 128 links. Account for
# both copies of the FAT and the two reserved entries in each table.
FAT_SIZE = (TOTAL - RESERVED + 2 + 129) // 130
DATA = RESERVED + 2 * FAT_SIZE
LABEL = b"XCORE DATA "
MARKER = b"xCore blocktest scratch v1"


def format_volume(file, blocktest):
    def write(lba, data):
        file.seek(lba * SECTOR)
        file.write(data)

    file.truncate((TOTAL + (33 if blocktest else 0)) * SECTOR)
    boot = bytearray(SECTOR)
    boot[:11] = b"\xeb\x58\x90XCORE   "
    struct.pack_into("<HBHBHHBHHHII", boot, 11, SECTOR, 1, RESERVED, 2, 0, 0, 0xf8,
                     0, 63, 255, 0, TOTAL)
    struct.pack_into("<IHHIHH", boot, 36, FAT_SIZE, 0, 0, 2, 1, 6)
    struct.pack_into("<BBBI11s8s", boot, 64, 0x80, 0, 0x29, 0x58434441, LABEL, b"FAT32   ")
    boot[-2:] = b"\x55\xaa"

    info = bytearray(SECTOR)
    struct.pack_into("<I", info, 0, 0x41615252)
    struct.pack_into("<IIII", info, 484, 0x61417272, TOTAL - DATA - 1, 3, 0)
    struct.pack_into("<I", info, 508, 0xaa550000)
    for base in (0, 6):
        write(base, boot)
        write(base + 1, info)
        write(base + 2, bytes(SECTOR - 2) + b"\x55\xaa")

    # Cluster 2 contains the root directory and its volume label.
    for start in (RESERVED, RESERVED + FAT_SIZE):
        write(start, struct.pack("<III", 0x0ffffff8, 0x0fffffff, 0x0fffffff))
    write(DATA, LABEL + b"\x08")
    if blocktest:
        # The transport test may touch only the 32 sectors before this tag.
        # All 33 extra sectors lie outside BPB_TotSec32.
        write(TOTAL + 32, MARKER)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--blocktest", action="store_true",
                        help="append a marked scratch area for the block transport test")
    parser.add_argument("output", type=Path, help="new image in an existing directory")
    args = parser.parse_args()
    try:
        with tempfile.NamedTemporaryFile(dir=args.output.parent, prefix=".xcore-") as file:
            format_volume(file, args.blocktest)
            file.flush()
            os.fsync(file.fileno())
            # Publish only a completed image. link fails atomically on any
            # existing destination, including a dangling symbolic link.
            os.link(file.name, args.output, follow_symlinks=False)
    except OSError as error:
        parser.error(f"cannot create {args.output}: {error.strerror}")


if __name__ == "__main__":
    main()
