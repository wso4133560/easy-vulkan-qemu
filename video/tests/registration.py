"""Opt-in host registration test. Select a scratch filesystem with TMPDIR."""
import hashlib
from pathlib import Path
import re
import sys
import tempfile

from replay import Capture
from transport import Bar, Client, MIB, check, launch, stop


def test(root, clip, require_pin):
    # At most one frame can be registered at this capacity. Two streams stay
    # active concurrently, then the first is abandoned without a CLOSE.
    cap = (clip.size + MIB - 1) // MIB
    check(clip.size * 2 > cap * MIB, "use a 720p or larger fixture")
    bar = Bar(root / "transport")
    p = launch(root, [bar], "--initialize", "--context", "shared", "--pin-mib", str(cap))
    try:
        other = Client(p, bar, 0, 11, clip.shape)
        check(other.request(1) == (0, clip.size), "other stream did not open")
        op, a, b, c, data = clip.packets[0]
        check(op == 1, "missing picture")
        bar.mem[MIB:MIB+len(data)] = data
        check(other.request(2, a, b, c) == (0, clip.size), "concurrent PICTURE failed")
        start = 8 * MIB
        before = hashlib.sha256(bar.mem[start:start+clip.size]).digest()
        total = 0
        for n in (12, 13, 14):
            _, frames = clip.play(Client(p, bar, 1, n, clip.shape))
            total += frames
            if n == 12:
                check(hashlib.sha256(bar.mem[start:start+clip.size]).digest() == before,
                      "concurrent output changed")
                other.release()
    finally:
        stop(p)
    log = (root / "run.log").read_text()
    check("could not unregister" not in log, log[-900:])
    sizes = [int(x) for x in re.findall(r"^registration .*? bytes=(\d+)$", log, re.MULTILINE)]
    check(len(sizes) == 4 and sizes[1] == 0, sizes)
    check(all(0 <= n <= cap * MIB for n in sizes), sizes)
    if require_pin:
        check(sizes[0] >= clip.size and sizes[0] == sizes[2] == sizes[3], sizes)
    print("PASS", sizes, total, "hashes, bounded registration, abandonment and reopen")


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4) or sys.argv[3:] not in ([], ["--require-pin"]):
        raise SystemExit("usage: registration.py HOST FIXTURE_DIR [--require-pin]")
    with tempfile.TemporaryDirectory() as tmp:
        test(Path(tmp), Capture(Path(sys.argv[2])), len(sys.argv) == 4)
