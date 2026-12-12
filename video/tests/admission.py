"""Opt-in NVDEC tests for cold, warmed and previously verified formats."""
from pathlib import Path
import re
import sys
import tempfile
import time

from replay import Capture
from transport import Bar, Client, check, launch, stop, wait


def scenario(folder, captures, kind):
    bar = Bar(folder / "private")
    log = folder / "run.log"
    profile = "strict" if kind == "strict" else "auto"
    proc = launch(folder, [bar], "--initialize", "--profile", profile,
                  "--timing", folder / "worker.csv")
    try:
        if kind == "warm":
            bar.put(24, 1)
            wait(proc, lambda: " av1_nv12 " in log.read_text())
            time.sleep(0.2)
        displayed = 0
        for i, clip in enumerate(captures + captures):
            client = Client(proc, bar, i % 2, i + 1, clip.shape)
            _, count = clip.play(client)
            displayed += count
            # The last decoder is reclaimed before a new capability check.
            time.sleep(0.5)
    finally:
        stop(proc)
    lines = log.read_text()
    approvals = re.findall(r"^open session=\d+ bar=0 slot=\d approval=(\w+)", lines, re.MULTILINE)
    n = len(captures)
    expected = ["hardware"] * n if kind != "strict" else ["created"] * n
    if kind == "cold":
        expected[0] = "created"
    check(approvals == expected + ["known"] * n, (kind, approvals, expected))
    print("PASS", kind, approvals, displayed, "display hashes")


if __name__ == "__main__":
    if not 3 <= len(sys.argv) <= 10:
        raise SystemExit("usage: admission.py HOST FIXTURE_DIR [up to 8 different sizes]")
    samples = [Capture(Path(name)) for name in sys.argv[2:]]
    check(len({s.shape for s in samples}) == len(samples), "sizes must differ")
    for name in ("cold", "warm", "strict"):
        with tempfile.TemporaryDirectory() as scratch:
            scenario(Path(scratch), samples, name)
