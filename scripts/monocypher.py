"""Stage only the pinned C implementation, public header and licence."""

import argparse
import hashlib
from pathlib import Path
import tarfile
import tempfile
from urllib.request import urlopen

NAME = "monocypher-4.0.3"
DIGEST = ("40904ada5c7ee4f7741733e38b69a30a4b0561cbffba5ffe7c2dce16136d5402"
          "51ec0d9056ff606510d3b5b708fb8a40db7e0870d4a0b2dc17ba2bfb880f8965")
CACHE = Path(__file__).resolve().parents[1] / ".cache/upstream"
ARCHIVE = CACHE / (NAME + ".tar.gz")
URL = "https://monocypher.org/download/" + ARCHIVE.name


def replace(path, data):
    if path.is_file() and path.read_bytes() == data:
        return
    path.parent.mkdir(exist_ok=True, parents=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        tmp.write(data)
    Path(tmp.name).replace(path)


def stage(archive, download):
    if not archive.is_file() and download:
        with urlopen(URL, timeout=45) as response:
            data = response.read(2 << 20)
        if hashlib.sha512(data).hexdigest() != DIGEST:
            raise SystemExit("Monocypher download did not match the pinned SHA-512")
        replace(archive, data)
    if not archive.is_file():
        raise SystemExit(f"Supply {archive} or run scripts/monocypher.py --download")
    with archive.open("rb") as stream:
        if hashlib.file_digest(stream, "sha512").hexdigest() != DIGEST:
            raise SystemExit(f"Monocypher checksum mismatch for {archive}")
        stream.seek(0)
        with tarfile.open(fileobj=stream, mode="r:gz") as source:
            for member in ("src/monocypher.c", "src/monocypher.h", "LICENCE.md"):
                with source.extractfile(f"{NAME}/{member}") as entry:
                    replace(CACHE / NAME / member, entry.read())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--download", action="store_true", help="fetch a missing archive")
    stage(ARCHIVE, parser.parse_args().download)
