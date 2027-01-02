"""Build a private GPT boot disk or refresh just its xCore ESP."""

import argparse
import fcntl
import json
import os
from pathlib import Path
import stat
import struct
import subprocess
import tempfile


SECTOR = 512
MIB = 1 << 20
ESP = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
MSR = "E3C9E316-0B5C-4DB8-817D-F92DF00215AE"
ROOT = "0FC63DAF-8483-4772-8E79-3D69D8477DE4"
ENROLL = b"xCore-enroll-v1\n"


def invoke(*args, cwd=None, commands=None):
    result = subprocess.run(args, cwd=cwd, input=commands, text=True,
                            capture_output=True, env={**os.environ, "LC_ALL": "C"})
    if result.returncode:
        raise ValueError(f"{args[0]} failed: {result.stderr or result.stdout}")
    return result.stdout


def geometry(image):
    if not stat.S_ISREG(image.lstat().st_mode):
        raise ValueError("expected a regular image file")
    invoke("sfdisk", "--verify", image)
    table = json.loads(invoke("sfdisk", "--json", image))["partitiontable"]
    parts = table["partitions"]
    if (table["label"] != "gpt" or table["sectorsize"] != SECTOR or
            [(p["type"].upper(), p["name"]) for p in parts] != [
                (ESP, "xCore ESP"), (MSR, "MSR"), (ROOT, "xCore root")] or
            parts[1]["size"] != 16 * MIB // SECTOR):
        raise ValueError("refusing to modify an unrelated disk")
    end = table["firstlba"]
    for part in parts:
        if part["start"] < end or part["size"] <= 0:
            raise ValueError("invalid partition extent")
        end = part["start"] + part["size"]
    if end > table["lastlba"] + 1 or end * SECTOR > image.stat().st_size:
        raise ValueError("truncated partition")
    return [(p["start"] * SECTOR, p["size"] * SECTOR) for p in parts]


def populate(directory, size):
    root = directory / "root.img"
    with root.open("xb") as stream:
        stream.truncate(size)
    invoke("mke2fs", "-q", "-t", "ext2", "-F", "-O", "none,filetype,sparse_super,large_file",
           "-b", "4096", "-I", "256", "-m", "0", "-L", "xCore",
           "-E", "lazy_itable_init=0,root_owner=1:1", root)
    (directory / "enrollment").write_bytes(ENROLL)
    # Only the first enrolled account owns the public root. No login has
    # numeric ID zero. Private records are reached through a separate grant.
    entries = {"/boot": "040555", "/tmp": "041777", "/home": "040755",
               "/.orphans": "040700", "/etc": "040700", "/etc/accounts": "0100600"}
    commands = []
    for name, mode in entries.items():
        commands.append(f"mkdir {name}" if mode.startswith("04") else f"write enrollment {name}")
        commands.extend(f"set_inode_field {name} {field} {value}" for field, value in
                        (("uid", 0), ("gid", 0), ("mode", mode)))
    invoke("debugfs", "-w", "-f", "-", "root.img", cwd=directory, commands="\n".join(commands) + "\n")
    if invoke("debugfs", "-R", "cat /etc/accounts", root).encode() != ENROLL:
        raise ValueError("failed to initialize the account store")
    invoke("e2fsck", "-fn", root)
    return root


def transfer(source, destination, count):
    zero = bytes(MIB)
    while count:
        size = min(count, len(zero))
        data = source.read(size)
        if len(data) != size:
            raise ValueError("unexpected end of image")
        if data == zero:
            destination.seek(size, os.SEEK_CUR)
        else:
            destination.write(data)
        count -= size


def refresh(image, volume):
    with image.open("r+b") as disk:
        # Exclude concurrent launches until the last ESP write is visible.
        fcntl.lockf(disk, fcntl.LOCK_EX | fcntl.LOCK_NB)
        (start, size), _, _ = geometry(image)
        if size % MIB or volume.stat().st_size != size:
            raise ValueError("ESP size differs from the existing disk")
        with volume.open("rb") as source:
            first = bytearray(source.read(MIB))
            if (len(first) != MIB or first[3:11] != b"XCORE   " or
                    first[510:512] != b"\x55\xaa" or first[82:90] != b"FAT32   "):
                raise ValueError("expected a boot volume produced by mkimage")
            for sector in (0, 6):
                struct.pack_into("<I", first, sector * SECTOR + 28, start // SECTOR)
            disk.seek(start)
            # A new ESP may contain shorter files. Clear old clusters too.
            for offset in range(0, size, MIB):
                data = first if not offset else source.read(MIB)
                before = disk.read(MIB)
                if len(data) != MIB or len(before) != MIB:
                    raise ValueError("truncated ESP")
                if before != data:
                    disk.seek(-MIB, os.SEEK_CUR)
                    disk.write(data)
        disk.flush()
        os.fsync(disk.fileno())


def prepare(image, volume, root_mib):
    if image.exists():
        refresh(image, volume)
        return
    if not 16 <= root_mib <= 32768 or volume.stat().st_size % MIB:
        raise ValueError("expected a MiB-aligned ESP and a 16..32768 MiB root volume")
    image.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=image.parent) as temp:
        directory = Path(temp).resolve()
        draft = directory / "disk.img"
        esp = volume.stat().st_size
        with draft.open("xb") as disk:
            os.fchmod(disk.fileno(), 0o600)
            disk.truncate(esp + (root_mib + 18) * MIB)
        layout = ["label: gpt", "unit: sectors", ""]
        offset = MIB
        for kind, name, length in ((ESP, "xCore ESP", esp), (MSR, "MSR", 16 * MIB),
                                   (ROOT, "xCore root", root_mib * MIB)):
            layout.append(f'start={offset // SECTOR}, size={length // SECTOR}, type={kind}, name="{name}"')
            offset += length
        invoke("sfdisk", "--no-reread", "--no-tell-kernel", "--quiet", draft,
               commands="\n".join(layout) + "\n")
        start, size = geometry(draft)[2]
        root = populate(directory, size)
        with draft.open("r+b") as disk, root.open("rb") as source:
            disk.seek(start)
            transfer(source, disk, size)
        refresh(draft, volume)
        os.link(draft, image)


def check(image):
    start, size = geometry(image)[2]
    with image.open("rb") as disk, tempfile.TemporaryDirectory(dir=image.parent) as temp:
        fcntl.lockf(disk, fcntl.LOCK_SH | fcntl.LOCK_NB)
        root = Path(temp) / "root.img"
        disk.seek(start)
        with root.open("xb") as output:
            output.truncate(size)
            transfer(disk, output, size)
        print(invoke("e2fsck", "-fn", root), end="")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--esp", type=Path, help="create a disk or update its firmware volume")
    action.add_argument("--check", action="store_true", help="run a read-only offline check")
    parser.add_argument("--root-mib", type=int, default=128, help="new ext2 capacity in MiB")
    args = parser.parse_args()
    try:
        if args.check:
            check(args.image)
        else:
            prepare(args.image, args.esp, args.root_mib)
    except (OSError, ValueError, KeyError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
