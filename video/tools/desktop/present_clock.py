"""Correlate private DWM QPC timings with QEMU and the canvas in a lab recording.

The serial markers give a clock estimate, not a shared frame ID. Attribute
only intervals to a window. The serial transport has positive and variable
latency. Never subtract two cross-domain timestamps to claim a GPU duration.
"""
import argparse
import csv
from datetime import datetime
from pathlib import Path
import json
import statistics

FIELDS = "entry gate flushed armed complete submit returned".split()


def load_events(path):
    with path.open() as f:
        rows = [dict((k, int(v)) for k, v in row.items()) for row in csv.DictReader(f)]
    if not rows or len({(r["pid"], r["hz"]) for r in rows}) != 1:
        raise ValueError("expected one DWM clock domain")
    if any(not r["dwm"] or r["result"] or r["hz"] <= 0 or not r["fence"]
           or any(r[a] > r[b] for a, b in zip(FIELDS, FIELDS[1:])) for r in rows):
        raise ValueError("failed or incomplete DWM present")
    rows.sort(key=lambda r: r["entry"])
    # This particular test requires one device, continuous strict fences and
    # a single flat recording. Missing events would inflate the longest gaps.
    if any(b["fence"] != a["fence"] + 1 for a, b in zip(rows, rows[1:])):
        raise ValueError("discontinuous DWM fence recording")
    return rows


def markers(text, hz):
    samples = [line.split() for line in text.splitlines()]
    if any(len(r) != 5 for r in samples):
        raise ValueError("malformed serial marker")
    if [(r[1], int(r[4])) for r in samples] != [(k, i) for k in "AB" for i in range(5)]:
        raise ValueError("expected five start and five end markers")
    if not all(int(r[3]) == hz for r in samples):
        raise ValueError("QPC frequency changed")
    return [int(s) - int(q) * 1e6 / hz for s, _, q, _, _ in samples]


def percentile(values, p):
    ordered = sorted(values)
    index = (len(ordered) - 1) * p
    i = int(index)
    return ordered[i] + (ordered[min(i + 1, len(ordered) - 1)] - ordered[i]) * (index - i)


def largest_gap(values):
    return max((y - x, x) for x, y in zip(values, values[1:]))


def analyze(base, events, key):
    raw = base / "raw" / key
    hz = events[0]["hz"]
    diffs = markers((raw / "clock-sync").read_text(), hz)
    clocks = [r.split() for r in (raw / "probe").read_text().splitlines()
              if r.startswith("EVQ-S ")]
    wall = statistics.median(int(r[-2]) - int(r[-1]) for r in clocks)
    commands = [datetime.fromisoformat(l.split()[0].replace("Z", "+00:00")).timestamp()
                * 1e6 - wall for l in (raw / "gpu-events").read_text().splitlines()
                if " virtio_gpu_cmd_set_scanout_blob " in l]
    anchor = min(diffs)
    samples = []
    gaps = []
    canvas = json.loads((base / "audit" / key / "content.json").read_text())["canvas"]
    for index, c in enumerate(canvas, 1):
        start = c["start"]
        aligned = [(r, {f: (r[f] * 1e6 / hz + anchor - start) / 1000 for f in FIELDS})
                   for r in events]
        times = [t for _, t in aligned if 0 <= t["entry"] < 6000]
        if len(times) < 100:
            raise ValueError("not enough presents in playback window")
        for r, t in aligned:
            if -100 <= t["entry"] < 6100:
                samples.append(dict(id=key, play=index, fence=r["fence"], tid=r["tid"],
                                    **{k: round(x, 5) for k, x in t.items()}))
        # Same two windows as the earlier host-only study. A window's
        # longest gaps may refer to different updates. Report both starts.
        for label, point in [("early", 0), ("two", 2000), ("play", None)]:
            lo, hi = (point - 75, point + 385) if point is not None else (0, 6000)
            t = [v for _, v in aligned if lo <= v["entry"] < hi]
            blob = [(v-start)/1000 for v in commands if lo <= (v-start)/1000 < hi]
            if len(t) < 2 or len(blob) < 2:
                raise ValueError("missing clock window")
            row = dict(id=key, play=index, window=label, n=len(t),
                       spread_us=max(diffs)-min(diffs),
                       marker_drift_us=min(diffs[5:])-min(diffs[:5]))
            for field in ("entry", "submit", "returned", "blob"):
                values = blob if field == "blob" else [v[field] for v in t]
                row[field + "_gap_ms"], row[field + "_start_ms"] = largest_gap(values)
            for name, a, b in (("pre", "entry", "gate"), ("flush", "gate", "flushed"),
                               ("arm", "flushed", "armed"), ("wait", "armed", "complete"),
                               ("gate", "gate", "complete"), ("cb", "submit", "returned"),
                               ("total", "entry", "returned")):
                durations = [v[b] - v[a] for v in t]
                row[name + "_median_ms"] = statistics.median(durations)
                row[name + "_p95_ms"] = percentile(durations, 0.95)
                row[name + "_max_ms"] = max(durations)
            gaps.append({k: round(v, 4) if isinstance(v, float) else v for k, v in row.items()})
    return samples, gaps


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("root", type=Path)
    ap.add_argument("keys", nargs="+")
    args = ap.parse_args()
    events = load_events(args.root / "meta/presents.csv")
    data = [analyze(args.root, events, k) for k in args.keys]
    for i, filename in enumerate(("presents-aligned.csv", "present-gaps.csv")):
        with (args.root / filename).open("x", newline="") as out:
            writer = csv.DictWriter(out, list(data[0][i][0]))
            writer.writeheader()
            for run in data:
                writer.writerows(run[i])
    for _, gaps in data:
        for r in gaps:
            print(*(r[k] for k in ("id", "play", "window", "n", "entry_gap_ms",
                                   "wait_median_ms", "wait_max_ms", "cb_max_ms", "blob_gap_ms")))


if __name__ == "__main__":
    main()
