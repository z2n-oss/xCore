#!/usr/bin/env python3
"""Measure pinned KVM cold boots and end-to-end foreground process creation."""

import argparse
from contextlib import chdir
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import select
import socket
import struct
import subprocess
from time import monotonic_ns as clock, sleep

LIVE = ("processes", "threads", "regions", "handles", "in_flight", "free_pages")
PROMPT = b"xcore> "
PROGRAMS = ("hello startup", "dynamic")


def check(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def request(stream, command):
    stream.write(json.dumps({"execute": command}).encode() + b"\n")
    while True:
        response = json.loads(stream.readline())
        if "event" in response:
            continue
        check("return" in response, f"QMP {command}: {response}")
        return response["return"]


def start(stream, pid, pins):
    check("QMP" in json.loads(stream.readline()), "missing QMP greeting")
    request(stream, "qmp_capabilities")
    check(not request(stream, "query-status")["running"], "QEMU ignored -S")
    threads = {cpu["cpu-index"]: cpu["thread-id"] for cpu in request(stream, "query-cpus-fast")}
    check(set(threads) == set(range(len(pins))) and len(set(threads.values())) == len(pins),
          "incorrect QEMU vCPU mapping")
    for index, host in enumerate(pins):
        tid = threads[index]
        check(Path(f"/proc/{pid}/task/{tid}").is_dir(), "vCPU outside this QEMU process")
        os.sched_setaffinity(tid, {host})
        check(os.sched_getaffinity(tid) == {host}, "vCPU binding failed")
    before = clock()
    request(stream, "cont")
    return before


class Console:
    def __init__(self, child, serial):
        self.child, self.serial = child, serial
        self.buffer = b""

    def until(self, marker=PROMPT, seconds=15):
        deadline = clock() + seconds * 10**9
        fd = self.child.stdout.fileno()
        while marker not in self.buffer:
            left = (deadline - clock()) / 10**9
            check(left > 0 and select.select([fd], [], [], left)[0], f"timeout for {marker!r}")
            block = os.read(fd, 4096)
            check(block, f"disconnected before {marker!r}")
            self.serial.write(block)
            self.buffer += block.replace(b"\r", b"")
            check(len(self.buffer) <= 1 << 20, "unbounded console output")
        end = clock()
        line, _, self.buffer = self.buffer.partition(marker)
        return line.decode(errors="replace"), end

    def command(self, text):
        data = text.encode() + b"\r"
        start = clock()
        self.child.stdin.write(data)
        self.child.stdin.flush()
        response, end = self.until()
        echo, _, output = response.partition("\n")
        check(echo == text, f"command echo for {text!r}: {response}")
        return output, end - start

    def stats(self):
        line = self.command("stats")[0].splitlines()[0]
        fields = dict(re.findall(r"(\w+)=(\d+)", line))
        return tuple(int(fields[key]) for key in LIVE)


def validate(program, text, cpus, seen):
    check("FAIL" not in text and "fault vector=" not in text, text)
    if program == "hello startup":
        match = re.fullmatch(r"Hello, startup!  pid=(\d+) cpu=(\d+)\n", text)
        check(match and int(match[1]) and int(match[2]) < cpus, f"invalid hello: {text}")
        pid = int(match[1])
        check(pid not in seen, f"reused live generation {pid}")
        seen.add(pid)
    else:
        lines = text.splitlines()
        check(len(lines) == 3 and lines[0].startswith("DYNAMIC PASS ") and
              lines[1:] == ["DYNAMIC FINI PASS", "DYNAMIC LATE TLS PASS"],
              f"incomplete dynamic run: {text}")


def file_commands(image):
    """Build byte-exact console expectations from the measured image's archive."""
    data = image.with_name("boot.xar").read_bytes()
    magic, count = struct.unpack_from("<4sI", data)
    check(magic == b"XCA2" and count, "missing XCA2 directory")
    listing = []
    contents = {}
    for i in range(count):
        name, start, size = struct.unpack_from("<32sQQ", data, 8 + i * 48)
        name = name.rstrip(b"\0").decode()
        listing.append(f"{name}  {size} bytes\n")
        if name in ("welcome.txt", "LICENSE"):
            text = data[start:start + size].decode().replace("\r", "")
            contents[name] = text if text.endswith("\n") else text + "\n"
    return {"ls /boot": ("list", "".join(listing)),
            "cat /boot/welcome.txt": ("short", contents["welcome.txt"]),
            "cat /boot/LICENSE": ("long", contents["LICENSE"]),
            "cat /boot/hello": ("elf", "ELF64 executable\n")}


def exercise(console, cpus, spawned, resumed, files):
    welcome, prompt = console.until(seconds=45)
    check(f"xCore  |  x86_64  |  {cpus} CPUs" in welcome, "wrong welcome banner")
    while True:
        probe = console.command("svc status boot-check")[0]
        check("boot-check  oneshot  " in probe and "failed" not in probe, probe)
        if "complete  last=success" in probe:
            break
        check(clock() - prompt < 10**10, "boot-check never completed")
        sleep(0.01)
    rows = [("prompt", 0, prompt - resumed), ("spawn_to_prompt", 0, prompt - spawned),
            ("boot_check", 0, clock() - resumed)]
    if files:
        # Exercise a partially filled last page and short names in a mutable directory.
        names = [f"d{i}" for i in range(17)]
        for name in names:
            check(not console.command(f"mkdir /tmp/{name}")[0], "creating test directory")
        files["ls /tmp"] = ("ram", "".join(f"{name}/\n" for name in names))
    seen = set()
    for iteration in range(13):
        for program in files or PROGRAMS:
            output, ns = console.command(program)
            if files:
                operation, expected = files[program]
                check(output == expected, f"incorrect output from {program}")
            else:
                validate(program, output, cpus, seen)
                operation = program.split()[0]
            if iteration:
                rows.append((operation, iteration, ns))
        if not iteration:
            before = console.stats()
    after = console.stats()
    closing = clock()
    console.child.stdin.write(b"shutdown\r")
    console.child.stdin.flush()
    console.until(b"Shutting down xCore")
    check(console.child.wait(timeout=10) == 0, "unclean QEMU exit")
    rows.append(("shutdown", 0, clock() - closing))
    return rows, before, after


def boot(directory, image, firmware, pins, files):
    directory.mkdir()
    command = [
        "qemu-system-x86_64", "-machine", "q35", "-accel", "kvm", "-cpu", "host",
        "-smp", str(len(pins)), "-m", "256M", "-nic", "none", "-display", "none",
        "-monitor", "none", "-serial", "stdio", "-bios", str(firmware),
        "-drive", f"if=virtio,format=raw,readonly=on,file={image}",
        "-debugcon", "file:kernel.log", "-no-reboot", "-S", "-qmp", "unix:qmp.sock,server=off",
    ]
    with (chdir(directory), open("serial.txt", "xb") as serial,
          open("qemu.stderr", "xb") as errors, socket.socket(socket.AF_UNIX) as server):
        server.bind("qmp.sock")
        try:
            server.listen(1)
            server.settimeout(10)
            spawned = clock()
            with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=errors) as child:
                try:
                    control, _ = server.accept()
                    with control, control.makefile("rwb", buffering=0) as qmp:
                        control.settimeout(10)
                        resumed = start(qmp, child.pid, pins)
                        return exercise(Console(child, serial), len(pins), spawned, resumed, files)
                finally:
                    if child.poll() is None:
                        child.kill()
        finally:
            Path("qmp.sock").unlink()


def capture(value):
    label, split, source = value.partition("=")
    path = Path(source if split else value).resolve(strict=True)
    image = path / "xcore.img" if path.is_dir() else path
    if not split:
        label = path.stem
    check(re.fullmatch(r"[\w.-]+", label) and image.is_file() and "," not in str(image),
          f"invalid input {value}")
    with image.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if path.is_dir() and (path / "SHA256SUMS").is_file():
        manifest = (path / "SHA256SUMS").read_text().splitlines()
        check(f"{digest}  xcore.img" in manifest, f"image hash mismatch for {value}")
    return label, image, digest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("variants", nargs="+", help="[LABEL=]archive-directory or [LABEL=]image")
    parser.add_argument("--output", type=Path, required=True, help="new trial directory")
    parser.add_argument("--cpus", type=int, nargs="+", default=[2, 8])
    parser.add_argument("--tags", nargs="+", default=["a", "b"])
    parser.add_argument("--pin", type=int, nargs="+", required=True)
    parser.add_argument("--files", action="store_true",
                        help="check listings and file output against the adjacent boot.xar")
    args = parser.parse_args()
    variants = [capture(value) for value in args.variants]
    firmware = Path(os.getenv("XCORE_OVMF", "/usr/share/edk2/x64/OVMF.4m.fd")).resolve(strict=True)
    check(all(re.fullmatch(r"\w+", tag) for tag in args.tags), "invalid boot tag")
    for group in (args.pin, args.cpus, args.tags, [v[0] for v in variants]):
        check(len(group) == len(set(group)), f"duplicate input in {group}")
    check(min(args.cpus) >= 2 and max(args.cpus) <= len(args.pin) and
          set(args.pin) <= os.sched_getaffinity(0), "need distinct, available host CPUs")
    out = args.output.resolve()
    out.mkdir(parents=True)
    labels = ["variant", "boot", "cpus"]
    with ((out / "samples.csv").open("x", newline="") as timing,
          (out / "live.csv").open("x", newline="") as live,
          (out / "boots.csv").open("x", newline="") as info):
        samples, counts, boots = (csv.writer(f, lineterminator="\n") for f in (timing, live, info))
        samples.writerow(labels + ["operation", "iteration", "host_ns"])
        counts.writerow(labels + ["phase", *LIVE])
        boots.writerow(labels + ["order", "host_vcpus", "image_sha256", "image", "firmware"])
        order = 0
        for i, tag in enumerate(args.tags):
            for cpus in (args.cpus if not i % 2 else args.cpus[::-1]):
                reverse = (i + args.cpus.index(cpus)) % 2
                pins = args.pin[:cpus]
                for label, image, digest in (variants[::-1] if reverse else variants):
                    key = [label, tag, cpus]
                    order += 1
                    print(*key, flush=True)
                    boots.writerow([*key, order, ",".join(map(str, pins)), digest, image, firmware])
                    info.flush()
                    files = file_commands(image) if args.files else None
                    rows, before, after = boot(out / f"{tag}-{cpus}-{label}", image,
                                               firmware, pins, files)
                    counts.writerow([*key, "warm", *before])
                    counts.writerow([*key, "before_shutdown", *after])
                    live.flush()
                    check(before[:-1] == after[:-1], f"{key} live counts changed: {before} -> {after}")
                    samples.writerows([*key, *row] for row in rows)
                    timing.flush()


if __name__ == "__main__":
    main()
