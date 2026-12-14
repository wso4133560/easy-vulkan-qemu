"""Capture an opt-in diagnostic recording from one test VM's IV42 BAR.

Arm before launching a player. Collect after its GPU process exits. These
operations never read or write either compressed input or decoded pixels.
"""
import argparse
import os
from pathlib import Path
import struct

from venus_timeline import HEADER, EVENT, LIMIT, OFFSET, events

INPUT = 1 << 20
SIZE = 32 << 20
MAGIC = b"EVQAVT01"


def header(f):
    if (os.fstat(f.fileno()).st_size != SIZE or
            f.read(16) != struct.pack("<8sII", b"EDGEIV42", 42, SIZE)):
        raise ValueError(f"{f.name} is not an IV42 BAR")
    f.seek(OFFSET)
    return HEADER.unpack(f.read(HEADER.size))


def arm(bar):
    with bar.open("r+b", buffering=0) as f:
        if header(f) != (bytes(8), 0, 0):
            raise ValueError(f"trace region in {bar} is busy or already armed")
        f.write(bytes(INPUT - OFFSET - HEADER.size))
        f.seek(OFFSET)
        f.write(HEADER.pack(MAGIC, 0, 0))


def collect(bar, output):
    with bar.open("r+b", buffering=0) as f:
        magic, n, lost = header(f)
        if magic != MAGIC:
            raise ValueError(f"{bar} is not armed")
        f.seek(OFFSET)
        raw = f.read(HEADER.size + min(n, LIMIT) * EVENT.size)
        if HEADER.unpack_from(raw) != (magic, n, lost):
            raise ValueError("trace is still being written")
        # Preserve an overflow or incomplete record for diagnosis, but never
        # report a truncated recording as successful. Refuse to overwrite.
        if n or lost:
            with output.open("xb") as out:
                out.write(raw)
        f.seek(OFFSET)
        f.write(bytes(HEADER.size))
    events(raw)
    return n


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("arm", "collect"))
    parser.add_argument("bar", type=Path)
    parser.add_argument("output", type=Path, nargs="?")
    args = parser.parse_args()
    if args.action == "arm" and not args.output:
        arm(args.bar)
    elif args.action == "collect" and args.output:
        print(collect(args.bar, args.output), "events")
    else:
        parser.error("specify the output file only for collect")
