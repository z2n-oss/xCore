"""Alternate archived xCore release builds on one pinned KVM machine."""

import argparse
import os
from pathlib import Path
import re
import subprocess

if __package__:
    from . import holdout
else:
    import holdout


def boot(directory, tag, cpus, pins, workload, driver, firmware, cpu, after_growth=False):
    name = f"{tag}-{workload}-{driver}-{cpus}"
    log = directory / "checks" / (name + "-kvm.log")
    image = directory / ("xcore.img" if driver == "scaling" else "locks.img")
    # Fixed KVM comparison machine. The interactive launcher also supports TCG
    # and alternate firmware transports. Keep their selection out of a trial.
    command = [
        directory / driver, name, str(cpus), "kvm", directory,
        "-machine", "q35", "-accel", "kvm", "-cpu", cpu, "-smp", str(cpus),
        "-m", "256M", "-nic", "none", "-display", "none", "-monitor", "none",
        "-serial", "stdio", "-bios", firmware,
        "-drive", f"if=virtio,format=raw,readonly=on,file={image}",
        "-debugcon", f"file:{log}", "-no-reboot",
    ]
    environment = dict(os.environ, XCORE_VCPU_MAP=",".join(map(str, pins[:cpus])),
                       XCORE_WORKLOAD=workload)
    environment.pop("XCORE_AFTER_GROWTH", None)
    if after_growth:
        environment["XCORE_AFTER_GROWTH"] = "1"
    print(directory.name, name, flush=True)
    with ((directory / (name + ".csv")).open("x") as output,
          (directory / (name + ".stderr")).open("x") as errors):
        subprocess.run(command, env=environment, stdout=output, stderr=errors, check=True)
    if after_growth:
        serial = log.with_suffix(".serial.txt").read_text(errors="replace")
        if "POPULATION PASS " not in serial:
            raise ValueError(f"{directory} did not run the requested growth step")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("variants", nargs="+", type=Path, help="trusted local capture directories")
    parser.add_argument("--cpus", nargs="+", type=int, default=[2, 4, 8])
    parser.add_argument("--pin", nargs="+", type=int, required=True, help="ordered host CPU IDs")
    parser.add_argument("--tags", nargs="+", default=["a", "b"], help="one tag per boot series")
    parser.add_argument("--mask-fsgsbase", nargs="+", type=Path, default=[], metavar="DIR",
                        help="hide FSGSBASE on the selected archived variants")
    parser.add_argument("--after-growth", nargs="+", type=Path, default=[], metavar="DIR",
                        help="run the population check before timing these captures")
    parser.add_argument("--timings", nargs="+", default=[])
    parser.add_argument("--locks", nargs="+", default=[], help="profile once in the first series")
    args = parser.parse_args()
    if min(args.cpus) < 2:
        parser.error("each comparison requires at least two guest CPUs")
    firmware = Path(os.getenv("XCORE_OVMF", "/usr/share/edk2/x64/OVMF.4m.fd"))
    if not firmware.is_file():
        parser.error("set XCORE_OVMF to an x86-64 OVMF image")
    if (len(args.pin) < max(args.cpus) or len(set(args.pin)) != len(args.pin)
            or not set(args.pin) <= os.sched_getaffinity(0)):
        parser.error("assign each vCPU to a different available host CPU")
    if set(args.mask_fsgsbase) - set(args.variants):
        parser.error("--mask-fsgsbase expects a subset of the input directories")
    if set(args.after_growth) - set(args.variants) or (args.after_growth and not args.timings):
        parser.error("--after-growth expects timing variants from the input directories")
    if not args.timings and not args.locks:
        parser.error("specify --timings or --locks")
    for values in (args.tags, args.timings, args.locks, args.variants, args.cpus):
        if len(values) != len(set(values)):
            parser.error(f"duplicate element in {values}")
    for token in args.tags + args.timings + args.locks:
        if not re.fullmatch(r"\w+", token):
            parser.error(f"invalid tag or workload {token}")
    # A boot outside the trace grid cannot be independently verified.
    for work in args.timings + args.locks:
        if work.startswith("holdout_"):
            for count in args.cpus:
                try:
                    holdout.plan(count, work)
                except ValueError as exc:
                    parser.error(f"{work} with {count} CPUs: {exc}")
    for directory in args.variants:
        subprocess.run(["sha256sum", "--check", "--quiet", "SHA256SUMS"],
                       check=True, cwd=directory)
        for tag in args.tags:
            if any(directory.glob(tag + "-*.csv")):
                parser.error(f"{tag} is already in use in {directory}")

    for i, tag in enumerate(args.tags):
        sizes = args.cpus if i % 2 == 0 else args.cpus[::-1]
        for cpus in sizes:
            variants = args.variants if (i + args.cpus.index(cpus)) % 2 == 0 else args.variants[::-1]
            for directory in variants:
                cpu = "host,-fsgsbase" if directory in args.mask_fsgsbase else "host"
                for work in args.timings:
                    boot(directory, tag, cpus, args.pin, work, "scaling", firmware, cpu,
                         directory in args.after_growth)
                if i == 0:
                    for work in args.locks:
                        boot(directory, tag, cpus, args.pin, work, "locks", firmware, cpu)


if __name__ == "__main__":
    main()
