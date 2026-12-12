"""Audit timestamped presentation events after capture. No GPU or browser dependency.

CSV input: stream,kind,us,pts_us,duration_us. Use one stream per uninterrupted
playback and one common monotonic clock per stream. Each displayable PTS has one
'decode' notification and may have repeated 'select' and 'submit' observations.
For each outstanding swap, 'pending' uses the start and duration, without a PTS.
Do not provide coded pictures that have no display timestamp as decode events.
"""
import argparse
import csv
from pathlib import Path
import re
import sys

FIELDS = ("stream", "kind", "us", "pts_us", "duration_us")
WINDOW = ("stream", "previous_pts_us", "next_pts_us", "frame_budget_us",
          "selection_interval_us", "skipped", "ready_before_previous",
          "ready_by_next", "longest_overlap_us", "full_budget_pending")


def load(source):
    rows = csv.DictReader(source)
    if tuple(rows.fieldnames or ()) != FIELDS:
        raise ValueError("expected " + ",".join(FIELDS))
    streams = {}
    for r in rows:
        key = r["stream"]
        kind = r["kind"]
        if (None in r or None in r.values() or
                not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}", key)):
            raise ValueError("invalid record at line %d" % rows.line_num)
        group = streams.setdefault(key, {"decode": {}, "select": {}, "submit": {}, "pending": []})
        stamp = int(r["us"])
        if kind == "pending":
            duration = int(r["duration_us"])
            if r["pts_us"] or duration <= 0:
                raise ValueError("invalid pending span at line %d" % rows.line_num)
            group["pending"].append((stamp, stamp + duration))
            continue
        if kind not in ("decode", "select", "submit") or r["duration_us"]:
            raise ValueError("invalid media event at line %d" % rows.line_num)
        pts = int(r["pts_us"])
        events = group[kind]
        if pts in events and kind == "decode":
            raise ValueError("duplicate decode timestamp, split seeks into distinct streams")
        events[pts] = min(stamp, events.get(pts, stamp))
    if not streams:
        raise ValueError("no streams")
    return streams


def _windows(key, group):
    dec, sel, sub = (group[k] for k in ("decode", "select", "submit"))
    if not dec:
        raise ValueError(key + " has no decode notifications")
    if any(p not in dec or t < dec[p] for p, t in sel.items()):
        raise ValueError(key + " selection with missing or later decode")
    if any(p not in sel or t < sel[p] for p, t in sub.items()):
        raise ValueError(key + " submission with missing or later selection")
    pts = sorted(dec)
    chosen = [i for i, p in enumerate(pts) if p in sel]
    waits = sorted(group["pending"])
    cursor = 0
    latest_end = None
    for i, j in zip(chosen, chosen[1:]):
        a, b = sel[pts[i]], sel[pts[j]]
        if b < a:
            raise ValueError(key + " selection order changed, split the stream at seeks")
        budget = pts[i + 1] - pts[i]
        missing = pts[i + 1:j]
        # Single-pass span sweep. Do not add two short waits and call them a
        # continuous stall. A fixed horizon also covers short selection pairs.
        while cursor < len(waits) and waits[cursor][0] <= a:
            end = waits[cursor][1]
            latest_end = max(end, latest_end) if latest_end is not None else end
            cursor += 1
        remaining = max(0, latest_end - a) if latest_end is not None else 0
        longest = min(b - a, remaining)
        while cursor < len(waits) and waits[cursor][0] < b:
            start, end = waits[cursor]
            longest = max(longest, min(b, end) - start)
            latest_end = max(end, latest_end) if latest_end is not None else end
            cursor += 1
        yield dict(stream=key, previous_pts_us=pts[i], next_pts_us=pts[j],
                   frame_budget_us=budget, selection_interval_us=b - a,
                   skipped=len(missing), ready_before_previous=sum(dec[p] <= a for p in missing),
                   ready_by_next=sum(dec[p] <= b for p in missing),
                   longest_overlap_us=longest, full_budget_pending=int(remaining >= budget))


def analyze(streams):
    totals = []
    windows = []
    for key, group in sorted(streams.items()):
        rows = list(_windows(key, group))
        windows.extend(rows)
        decoded = len(group["decode"])
        selected = len(group["select"])
        gaps = [w for w in rows if w["skipped"]]
        normal = [w for w in rows if not w["skipped"]]
        totals.append(dict(stream=key, decoded=decoded, selected=selected,
                           selected_without_submit=selected - len(group["submit"]),
                           unselected=decoded - selected,
                           outside=decoded - selected - sum(w["skipped"] for w in gaps),
                           gap_intervals=len(gaps), normal_intervals=len(normal),
                           gaps_pending=sum(w["full_budget_pending"] for w in gaps),
                           normal_pending=sum(w["full_budget_pending"] for w in normal)))
    return totals, windows


def _merged(spans):
    result = []
    for start, end in sorted(spans):
        if result and start <= result[-1][1]:
            result[-1] = (result[-1][0], max(result[-1][1], end))
        else:
            result.append((start, end))
    return result


def _intersect(left, right):
    """Both inputs contain sorted, disjoint half-open intervals."""
    i = j = 0
    while i < len(left) and j < len(right):
        a, b = left[i]
        c, d = right[j]
        if max(a, c) < min(b, d):
            yield max(a, c), min(b, d)
        if b <= d:
            i += 1
        else:
            j += 1


def _coverage(spans, bounds):
    # Consecutive selections partition the same monotonic clock. A long
    # operation can cross a boundary and contribute to both sides.
    i = 0
    for a, b in bounds:
        while i < len(spans) and spans[i][1] <= a:
            i += 1
        covered = 0
        j = i
        while j < len(spans) and spans[j][0] < b:
            start, end = spans[j]
            covered += min(end, b) - max(start, a)
            j += 1
        yield covered


def add_stages(streams, windows, source):
    """Append wall-clock coverage, not a sum of overlapping job durations.

    Only call on intervals from analyze(). A blank means no timing source
    for that stream and label, or no outstanding-swap records at all.
    """
    reader = csv.DictReader(source)
    if tuple(reader.fieldnames or ()) != ("stream", "stage", "us", "duration_us"):
        raise ValueError("expected stream,stage,us,duration_us")
    grouped = {s: {} for s in streams}
    for r in reader:
        if (None in r or None in r.values() or r["stream"] not in grouped or
                not re.fullmatch(r"[A-Za-z][A-Za-z0-9_.-]{0,63}", r["stage"])):
            raise ValueError("invalid stage at line %d" % reader.line_num)
        a, duration = int(r["us"]), int(r["duration_us"])
        if duration <= 0:
            raise ValueError("invalid stage duration at line %d" % reader.line_num)
        grouped[r["stream"]].setdefault(r["stage"], []).append((a, a + duration))
    names = sorted({name for group in grouped.values() for name in group})
    if not names:
        raise ValueError("no stages")
    per_stream = {s: [] for s in streams}
    for w in windows:
        per_stream[w["stream"]].append(w)
    cols = [prefix + name + "_us" for name in names for prefix in ("stage_", "pending_")]
    for stream, rows in per_stream.items():
        sel = streams[stream]["select"]
        bounds = [(sel[w["previous_pts_us"]], sel[w["next_pts_us"]]) for w in rows]
        waits = _merged(streams[stream]["pending"])
        for name in names:
            spans = _merged(grouped[stream].get(name, ()))
            during = list(_intersect(spans, waits))
            for w, count, waiting in zip(rows, _coverage(spans, bounds), _coverage(during, bounds)):
                w["stage_" + name + "_us"] = count if spans else ""
                w["pending_" + name + "_us"] = waiting if spans and waits else ""
    return cols


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("events", type=Path)
    parser.add_argument("--windows", type=Path, help="create a new CSV with per-selection intervals")
    parser.add_argument("--stages", type=Path, help="add stage and pending coverage to --windows")
    args = parser.parse_args()
    if args.stages and not args.windows:
        parser.error("--stages requires --windows")
    try:
        with args.events.open(encoding="utf-8-sig", newline="") as source:
            streams = load(source)
        totals, windows = analyze(streams)
        columns = list(WINDOW)
        if args.stages:
            with args.stages.open(encoding="utf-8-sig", newline="") as source:
                columns.extend(add_stages(streams, windows, source))
        if args.windows:
            with args.windows.open("x", encoding="utf-8", newline="") as target:
                writer = csv.DictWriter(target, columns)
                writer.writeheader()
                writer.writerows(windows)
    except (ValueError, OSError, csv.Error) as exc:
        parser.error(str(exc))
    out = csv.DictWriter(sys.stdout, totals[0].keys(), lineterminator="\n")
    out.writeheader()
    out.writerows(totals)


if __name__ == "__main__":
    main()
