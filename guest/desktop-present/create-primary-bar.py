#!/usr/bin/env python3
"""Create a new private, version-1 easy-vulkan primary IVSHMEM backing."""
import argparse
import os
from pathlib import Path
import secrets

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path)
    parser.add_argument("--mib", type=int, choices=(8, 16, 32, 64, 128), default=32)
    args = parser.parse_args()
    total = args.mib << 20
    fd = os.open(args.path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        with os.fdopen(fd, "wb") as output:
            output.write(b"EVQBAR01" + secrets.token_bytes(16))
            output.truncate(total)
    except BaseException:
        args.path.unlink(missing_ok=True)
        raise
    slot = ((total - (4 << 20) - (64 << 10)) // 2) & ~63
    print(f"{args.path.resolve()} size={total} slot={slot} pixel_bytes={slot - 64}")

if __name__ == "__main__":
    main()
