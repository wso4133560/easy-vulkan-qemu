"""Opt-in multi-stream NVDEC footprint and service times. Requires nvidia-smi."""
from concurrent.futures import ThreadPoolExecutor
import csv
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile
import threading
import time

from replay import Capture
from transport import Bar, Client, check, launch, stop


def memory(pid):
    text = subprocess.check_output(["nvidia-smi", "--query-compute-apps=pid,used_gpu_memory",
                                    "--format=csv,noheader,nounits"], text=True, timeout=10)
    values = [int(size) for proc, size in csv.reader(text.splitlines()) if int(proc) == pid]
    check(len(values) <= 1, "ambiguous GPU allocation")
    return values[0] if values else 0


def measure(root, captures, context):
    count = len(captures)
    bars = [Bar(root / f"bar-{i}") for i in range((count + 1) // 2)]
    trace = root / "worker.csv"
    p = launch(root, bars, "--initialize", "--context", context, "--timing", trace,
               "--hint-ms", "900", "--fresh-ms", "600", "--idle-ms", "1300")
    try:
        start = memory(p.pid)
        check(start == 0, "GPU memory allocated before first request")
        samples = []
        # Once all decoders have delivered a picture, keep every stream live
        # until the three samples have been taken. Do not sample during timing.
        def snapshot():
            samples.extend(memory(p.pid) for _ in range(3))
            check(min(samples) > 0, "no compute process observed")

        opened = threading.Barrier(count, timeout=30)
        decoded = threading.Barrier(count, action=snapshot, timeout=30)
        with ThreadPoolExecutor(count) as threads:
            jobs = [threads.submit(clip.play, Client(p, bars[i // 2], i % 2, 10 + i, clip.shape),
                                   opened, decoded.wait) for i, clip in enumerate(captures)]
            frames, hashes = map(sum, zip(*(job.result() for job in jobs)))
        limit = time.monotonic() + 6
        while memory(p.pid):
            check(time.monotonic() < limit, "GPU context retained after deadline")
            time.sleep(0.1)
    except BaseException:
        print((root / "run.log").read_text()[-1200:], file=sys.stderr)
        raise
    finally:
        stop(p)

    with trace.open() as stream:
        rows = list(csv.DictReader(stream))
    check(len(rows) == frames + 2 * count and all(int(row["status"]) == 0 for row in rows),
          "timing record count/status mismatch")
    steady = [row for row in rows if row["op"] == "2" and int(row["frames"]) > 1]
    check(len(steady) == frames - count and len(steady) > 1, "insufficient samples")
    us = [(int(row["publish_hi_ns"]) - int(row["pickup_ns"])) / 1000 for row in steady]
    span = max(int(row["publish_hi_ns"]) for row in steady) - min(int(row["pickup_ns"]) for row in steady)
    return dict(context=context, streams=count, pid=p.pid, pictures=frames, hashes=hashes,
                active_mib=statistics.median(samples), expired_mib=0,
                median_us=round(statistics.median(us), 3),
                p95_us=round(statistics.quantiles(us, n=100, method="inclusive")[94], 3),
                elapsed_ms=round(span / 1e6, 3))


if __name__ == "__main__":
    if not 4 <= len(sys.argv) <= 26:
        raise SystemExit("usage: contexts.py HOST FIXTURE_DIR FIXTURE_DIR [...]")
    clips = [Capture(Path(name)) for name in sys.argv[2:]]
    for index, mode in enumerate(("private", "shared", "shared", "private")):
        with tempfile.TemporaryDirectory() as tmp:
            result = measure(Path(tmp), clips, mode)
        if not index:
            output = csv.DictWriter(sys.stdout, result.keys(), lineterminator="\n")
            output.writeheader()
        output.writerow(result)
        sys.stdout.flush()
