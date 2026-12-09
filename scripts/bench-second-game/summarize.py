"""Decode Q2 serial evidence and calculate frame times for the fixed recorded demo."""
import argparse
import base64
import csv
import gzip
import hashlib
import io
import json
import re
import statistics
from collections import Counter, defaultdict
from pathlib import Path


def percentile(values, percent):
    ordered = sorted(values)
    rank = (len(ordered) - 1) * percent / 100
    first = int(rank)
    return ordered[first] + (ordered[min(first + 1, len(ordered) - 1)] - ordered[first]) * (rank - first)


def decode_run(path):
    tag = path.stem
    text = path.read_text(encoding="utf-8", errors="replace")
    if f"Q2 DONE {tag}" not in text:
        raise ValueError(f"{tag}: incomplete run")
    blobs = defaultdict(list)
    for line in text.splitlines():
        if line.startswith("BLOB "):
            _, kind, payload = line.split(" ", 2)
            blobs[kind].append(payload)
    decoded = {k: gzip.decompress(base64.b64decode("".join(v), validate=True)) for k, v in blobs.items()}
    for kind, ext in (("frames", "csv"), ("capture", "png"), ("console", "console"), ("stderr", "stderr")):
        if kind in decoded:
            path.with_suffix("." + ext).write_bytes(decoded[kind])
    console = decoded["console"].decode("latin1")
    if "resolution: 640x480" not in console or "ref_vk version:" not in console:
        raise ValueError(f"{tag}: missing renderer or actual extent")
    match = re.search(r"^(\d+) frames,\s*([\d.]+) seconds:\s*([\d.]+) fps", console, re.M)
    if not match:
        raise ValueError(f"{tag}: missing timedemo result")
    rows = list(csv.DictReader(io.StringIO(decoded["frames"].decode("ascii"))))
    count = int(match[1])
    server = [int(r["server_frame"]) for r in rows]
    if count != 633 or len(rows) != count or server != list(range(137, 769)) + [768]:
        raise ValueError(f"{tag}: replay coverage differs from the stock demo preflight")
    freq = int(rows[0]["frequency"])
    ticks = [int(r["qpc"]) for r in rows]
    if freq <= 0 or any(int(r["frequency"]) != freq for r in rows):
        raise ValueError(f"{tag}: inconsistent timer frequency")
    intervals = [(b - a) * 1000 / freq for a, b in zip(ticks, ticks[1:])]
    if min(intervals) <= 0:
        raise ValueError(f"{tag}: out-of-order timestamps")
    result = dict(tag=tag, frames=count, intervals=len(intervals), seconds=float(match[2]),
                  fps=float(match[3]), mean_ms=statistics.mean(intervals),
                  p50_ms=percentile(intervals, 50), p95_ms=percentile(intervals, 95),
                  p99_ms=percentile(intervals, 99), max_ms=max(intervals),
                  device=re.search(r"deviceName:\s*(.+)",console)[1].strip(),
                  present_mode=re.search(r"using present mode:\s*(.+)",console,re.I)[1].strip(),
                  replay_frame_ids_sha256=hashlib.sha256(",".join(map(str,server)).encode()).hexdigest())
    result["profile"] = [line[4:] for line in text.splitlines() if line.startswith("API ")]
    if "capture" in decoded:
        result["capture_sha256"] = hashlib.sha256(decoded["capture"]).hexdigest()
    renderer = path.with_suffix(".renderer")
    if renderer.exists():
        log = renderer.read_text()
        buckets = defaultdict(Counter)
        for size, backend, reason in re.findall(r"direct-map allocation id=\d+ bytes=(\d+) offset=\d+ backend=(\S+) reason=(\S+)",log):
            buckets[backend + "/" + reason].update(allocations=1, bytes=int(size))
        result["allocations"] = dict(buckets)
        result["server_counters"] = [line for line in log.splitlines() if line.startswith(("ready-wait ", "command-ring:", "inline-result ", "direct-cache ", "fence-timing "))]
    return result


def compare_images(path, reference):
    from PIL import Image
    import numpy as np
    current = np.asarray(Image.open(path).convert("RGB"), dtype=np.float64)
    expected = np.asarray(Image.open(reference).convert("RGB"), dtype=np.float64)
    if current.shape != (480, 640, 3) or current.shape != expected.shape:
        raise ValueError(f"{path}: screenshot sizes differ, got {current.shape} and {expected.shape}")
    error = np.abs(current - expected)
    # Correlation of the image structure complements absolute error when a driver uses a different transfer function.
    actual_luma = current @ [0.2126, 0.7152, 0.0722]
    expected_luma = expected @ [0.2126, 0.7152, 0.0722]
    if np.std(actual_luma) < 1 or np.std(expected_luma) < 1:
        raise ValueError(f"{path}: uniform screenshot")
    return dict(reference=reference.name, rgb_mean=current.mean(axis=(0, 1)).tolist(),
                mean_absolute_rgb_error=float(error.mean()),
                fraction_channels_within_8=float((error <= 8).mean()),
                luma_correlation=float(np.corrcoef(actual_luma.ravel(),expected_luma.ravel())[0,1]))

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("files", type=Path, nargs="+")
    parser.add_argument("--reference", type=Path, help="Independent known-good 640x480 replay frame 256 PNG")
    args = parser.parse_args()
    results = []
    for path in args.files:
        result = decode_run(path)
        capture = path.with_suffix(".png")
        if args.reference and capture.exists():
            result["visual"] = compare_images(capture, args.reference)
        results.append(result)
    print(json.dumps(results, indent=2))
