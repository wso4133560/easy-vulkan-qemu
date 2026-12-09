#!/usr/bin/env python3
"""Materialize the pinned easy Vulkan renderer and ICD sources in a new directory."""
import argparse
import hashlib
import io
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request

COMMIT = "411bfb824cf7537bfa72992d7b0d724352a4ce6d"
ARCHIVE_SHA256 = "d95247dc15eb895ad285cec684c1667050ba14e91b013d6318500a2c833e736a"
URL = f"https://codeload.github.com/water-chika/vulkan_remote/tar.gz/{COMMIT}"
PATCHES = Path(__file__).resolve().parents[2] / "patches" / "vulkan_remote"


def prepare(destination, data):
    if hashlib.sha256(data).hexdigest() != ARCHIVE_SHA256:
        raise ValueError("The archive does not match the pinned vulkan_remote source.")
    if destination.exists() or destination.is_symlink():
        raise FileExistsError(f"Choose a new source directory: {destination}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
            # Only the archive with the pinned hash reaches extraction.
            archive.extractall(tmp)
        source = Path(tmp) / f"vulkan_remote-{COMMIT}"
        subprocess.run(["git", "init", "-q", str(source)], check=True)
        for name in (PATCHES / "series").read_text(encoding="utf-8").splitlines():
            if name.strip():
                subprocess.run(["git", "-C", str(source), "-c", "core.autocrlf=false",
                                "apply", str(PATCHES / name.strip())], check=True)
        shutil.rmtree(source / ".git")
        source.rename(destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--archive", type=Path, help="local copy of the pinned upstream tar.gz")
    args = parser.parse_args()
    if args.archive:
        data = args.archive.read_bytes()
    else:
        with urllib.request.urlopen(URL, timeout=60) as response:
            data = response.read()
    prepare(args.destination.absolute(), data)


if __name__ == "__main__":
    main()
