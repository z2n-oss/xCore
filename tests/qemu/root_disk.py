"""Independent checks and private fault images for system/root."""

import hashlib
from pathlib import Path
import shutil
import struct
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from system_disk import MIB, geometry, invoke, transfer


def digest(stream, start, length):
    stream.seek(start)
    result = hashlib.sha256()
    while length:
        data = stream.read(min(MIB, length))
        if not data:
            raise ValueError("short read while checking the partition boundary")
        result.update(data)
        length -= len(data)
    return result.hexdigest()


def measure(image):
    (boot, span), _, (start, size) = geometry(image)
    end = image.stat().st_size
    with image.open("rb") as disk:
        disk.seek(start + 1024 + 56)
        magic, state = struct.unpack("<HH", disk.read(4))
        if magic != 0xef53 or state not in (0, 1):
            raise ValueError("unexpected ext2 superblock")
        outside = (digest(disk, 0, boot), digest(disk, boot + span, start - boot - span),
                   digest(disk, start + size, end - start - size))
        return (*outside, digest(disk, boot, span), digest(disk, start, size), str(state))


def damage(source, fault, action):
    """Only edit a new, private copy. Never open a developer disk for writing."""
    start, size = geometry(source)[2]
    with tempfile.TemporaryDirectory(dir=source.parent) as directory:
        root = Path(directory) / "root.img"
        with source.open("rb") as disk, root.open("xb") as extracted:
            disk.seek(start)
            extracted.truncate(size)
            transfer(disk, extracted, size)
        if action == "missing":
            invoke("debugfs", "-w", "-R", "rm /etc/accounts", root)
        else:
            block = int(invoke("debugfs", "-R", "bmap /etc/accounts 0", root))
            with root.open("r+b") as file:
                file.seek(1024 + 24)
                block_size = 1024 << struct.unpack("<I", file.read(4))[0]
                if not block or block * block_size >= size:
                    raise ValueError("invalid test account block")
                # The count and version still decode. The digest must fail.
                file.seek(block * block_size + 40)
                value = file.read(1)
                file.seek(-1, 1)
                file.write(bytes([value[0] ^ 1]))
        invoke("e2fsck", "-fn", root)
        with fault.open("xb") as disk, source.open("rb") as original, root.open("rb") as edited:
            disk.truncate(source.stat().st_size)
            transfer(original, disk, start)
            transfer(edited, disk, size)
            original.seek(start + size)
            shutil.copyfileobj(original, disk)


def audit(source, action):
    image = source.with_name("fault.img")
    state = source.with_name("sectors")
    if action in ("missing", "corrupt"):
        damage(source, image, action)
    elif action not in ("dirty", "unchanged"):
        image = source
    current = measure(image)
    if action not in ("dirty", "unchanged") and current[-1] != "1":
        raise ValueError("a clean shutdown did not mark the root clean")
    if action == "dirty" and current[-1] != "0":
        raise ValueError("unsynchronized writes did not mark the root dirty")
    if action in ("check", "refresh", "unchanged"):
        previous = tuple(state.read_text().splitlines())
        if action == "check" and previous[:4] != current[:4]:
            raise ValueError("a guest modified sectors outside the root partition")
        if action == "refresh" and (previous[:3] != current[:3] or
                                    previous[3] == current[3] or previous[4:] != current[4:]):
            raise ValueError("refresh must replace only the ESP")
        if action == "unchanged" and previous != current:
            raise ValueError("a recovery boot changed the damaged disk")
    state.write_text("".join(value + "\n" for value in current))


if __name__ == "__main__":
    audit(Path(sys.argv[1]), sys.argv[2])
