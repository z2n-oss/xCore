"""Stage only the upstream runtime inputs for an optional xCore hosted build."""

import argparse
import hashlib
from pathlib import Path, PurePosixPath
import shutil
import tarfile
import tempfile
from urllib.request import urlopen

VERSION = "23.1.7"
SHA256 = "dad1251bcc0b96000c6dc68097b571b7de9794cb77c30c0adbd35d297de6923c"
TREE = f"llvm-project-{VERSION}.src"
ARCHIVE = TREE + ".tar.xz"
URL = f"https://github.com/llvm/llvm-project/releases/download/llvmorg-{VERSION}/{ARCHIVE}"
CACHE = Path(__file__).resolve().parents[1] / ".cache/upstream"
PARTS = {
    "llvm": ("LICENSE.TXT",),
    "libcxx": ("LICENSE.TXT", "include", "src"),
    "libc": ("LICENSE.TXT", "shared", "src/__support", "hdr",
             "include/llvm-libc-types", "include/llvm-libc-macros"),
    "libcxxabi": ("LICENSE.TXT", "include", "src"),
    "libunwind": ("LICENSE.TXT", "include", "src"),
    "compiler-rt": ("LICENSE.TXT", "include", "lib/builtins"),
}


def selected(name):
    parts = PurePosixPath(name).parts
    if len(parts) < 3 or parts[0] != TREE or ".." in parts:
        return False
    relative = PurePosixPath(*parts[2:])
    return any(relative.is_relative_to(path) for path in PARTS.get(parts[1], ()))


def stage(source, cache):
    target = cache / TREE
    with source.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != SHA256:
            raise SystemExit(f"checksum mismatch for {source}")
        if target.exists():
            if not (target / ".source-sha256").is_file() or (
                target / ".source-sha256"
            ).read_text().strip() != SHA256:
                raise SystemExit(f"unexpected source directory {target}")
            if not all((target / project / path).exists()
                       for project, paths in PARTS.items() for path in paths):
                raise SystemExit(f"incomplete or stale cache. Move {target} aside and retry")
            return
        stream.seek(0)
        with tempfile.TemporaryDirectory(dir=cache) as staging:
            root = Path(staging) / TREE
            with tarfile.open(fileobj=stream, mode="r|xz") as archive:
                for member in archive:
                    if member.isfile() and selected(member.name):
                        archive.extract(member, staging, filter="data")
            for project, paths in PARTS.items():
                for path in paths:
                    if not (root / project / path).exists():
                        raise SystemExit(f"missing upstream input {project}/{path}")
            (root / ".source-sha256").write_text(SHA256 + "\n")
            root.rename(target)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group()
    choice.add_argument("--archive", type=Path, help="use a local release tarball")
    choice.add_argument("--download", action="store_true", help="fetch the release if missing")
    args = parser.parse_args()
    CACHE.mkdir(parents=True, exist_ok=True)
    source = args.archive or CACHE / ARCHIVE
    if source.is_file():
        stage(source, CACHE)
    elif args.download:
        with tempfile.TemporaryDirectory(dir=CACHE) as staging:
            pending = Path(staging) / ARCHIVE
            with urlopen(URL, timeout=120) as response, pending.open("xb") as output:
                shutil.copyfileobj(response, output)
            stage(pending, CACHE)
            pending.rename(source)
    else:
        parser.error(f"missing {source}. Supply --archive or --download")
    print(CACHE / TREE)


if __name__ == "__main__":
    main()
