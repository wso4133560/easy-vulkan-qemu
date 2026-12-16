"""Guest QPC correlation for a 60 fps isolated AV1 test, with a separate canvas clock.

Use actual media PTS only on the page and independently classified canvas.
DXGI calls, driver sequence numbers and DWM events carry no video-frame IDs.
"""
import argparse
import csv
import json
import math
from pathlib import Path
import re
import sys

import present_clock


def page_offset(anchors):
    """QPC microseconds minus performance.now() microseconds, bounded by loopback."""
    if not anchors or any(not (0 <= a <= c and q > 0 and math.isfinite(a + q + c))
                          for a, q, c in anchors):
        raise ValueError("invalid page clocks")
    # Allow 0.1 ms coarsening of each page timestamp and 1 us truncation.
    low = max(q - 1000 * c - 101 for a, q, c in anchors)
    high = min(q - 1000 * a + 101 for a, q, c in anchors)
    if high < low:
        raise ValueError("inconsistent page clocks")
    return (low + high) / 2, (high - low) / 2


def edge_processes(serial, key):
    ids = re.findall(r"^Edge pid=(\d+) tag=venus-short-(\d+) ", serial, re.M)
    if len(ids) != 1 or ids[0][1] != key:
        raise ValueError("expected unique Edge launch")
    entries = [tuple(map(int, row)) for row in re.findall(
        r"^EVQ_EDGE_CHILD (\d+) (\d+) (\d+)", serial, re.M)]
    pids = {pid for _, pid, _ in entries}
    root = int(ids[0][0])
    if (len({q for q, _, _ in entries}) != 1 or len(entries) != len(pids)
            or root not in pids):
        raise ValueError("missing or ambiguous Edge process snapshot")
    found = {root}
    while True:
        more = {pid for _, pid, parent in entries if parent in found} - found
        if not more:
            break
        found |= more
    return found


def focus(left, right):
    """Include an interval if it crosses or touches PTS 6..10, numbered from zero."""
    return left <= 10 and right >= 6


def longest(samples, field, bounds=None):
    pairs = zip(samples, samples[1:])
    choices = [(b[field] - a[field], a, b) for a, b in pairs
               if bounds is None or bounds(a, b)]
    if not choices:
        raise ValueError("no intervals for " + field)
    return max(choices, key=lambda x: x[0])


def video(run):
    readings = [x for x in run["mediaClock"] if x[5] is not None]
    if len(readings) != len(run["frames"]) or not readings:
        raise ValueError("unpaired video callbacks")
    play = run["playMs"]
    rows = []
    for frame, clock in zip(run["frames"], readings):
        _, media, n = frame
        t, cur, _, total, drops, pts, presented, expected, cost = clock
        if (abs(media - pts) > .00001 or abs(pts * 60 - round(pts * 60)) > .01
                or (rows and n <= rows[-1]["count"])):
            raise ValueError("inconsistent callback metadata")
        if pts >= 1:
            break
        rows.append(dict(pts=round(pts * 60), count=n, callback=t-play,
                         presentation=presented-play, expected=expected-play,
                         duration=None if cost is None else cost * 1000,
                         current=cur * 1000, total=total, drops=drops))
    gap, a, b = longest(rows, "presentation", lambda x, y: focus(x["pts"], y["pts"]))
    return rows, dict(video_ms=gap, video_left=a["pts"], video_right=b["pts"],
                      skipped_callbacks=b["count"] - a["count"] - 1,
                      callback_ms=b["callback"]-a["callback"],
                      drop_change=b["drops"]-a["drops"], total_change=b["total"]-a["total"],
                      left_ms=a["presentation"], right_ms=b["presentation"])


def read_events(path):
    rows = []
    with path.open(newline="") as f:
        for row in csv.DictReader(f):
            if row["provider"] not in ("dxgi", "dwm"):
                raise ValueError("unexpected provider")
            rows.append({k: v if k == "provider" else int(v) for k, v in row.items()})
    return sorted(rows, key=lambda x: x["qpc"])


def window(events, pids, dwm, hz, origin):
    """Keep only the guest launch's Edge tree and the DWM PID from the driver."""
    result = []
    for r in events:
        t = (r["qpc"] * 1e6 / hz - origin) / 1000
        if not -100 <= t <= 1100:
            continue
        if r["provider"] == "dwm" and r["pid"] == dwm:
            name = "dwm"
        elif r["provider"] == "dxgi" and r["pid"] in pids:
            name = "edge"
        else:
            continue
        result.append(dict(ms=t, source=name, **r))
    return result


def detail(key, index, table, rows):
    for row in rows:
        table.append(dict(id=key, play=index, **row))


def stat_interval(prefix, seconds, start, end):
    # Restrict to a common window using the browser's measured coordinates.
    times = seconds
    overlaps = [(y-x, x, y) for x, y in zip(times, times[1:]) if x < end and y > start]
    if not overlaps:
        raise ValueError("insufficient coverage for " + prefix)
    gap, a, b = max(overlaps)
    return {prefix+"_ms": gap, prefix+"_a": a, prefix+"_b": b}


def canvas_window(base, key, index, host_origin):
    audit = base / "audit" / key
    c = json.loads((audit / "content.json").read_bytes())["canvas"][index-1]
    samples = []
    with (audit / "canvas.csv").open() as f:
        for r in csv.DictReader(f):
            if c["seq_start"] <= int(r["seq"]) <= c["seq_end"]:
                pts = int(r["frame"])
                if pts >= 60:
                    break
                if pts < 0:
                    raise ValueError("unclassified first second")
                if not samples or samples[-1]["pts"] != pts:
                    samples.append(dict(pts=pts, ms=(int(r["sample_us"])-host_origin)/1000))
    if any(a["pts"] >= b["pts"] for a, b in zip(samples, samples[1:])):
        raise ValueError("reversed first second")
    gap, a, b = longest(samples, "ms", lambda x, y: focus(x["pts"], y["pts"]))
    return samples, dict(canvas_ms=gap, canvas_left=a["pts"], canvas_right=b["pts"],
                         approx_start=a["ms"], approx_end=b["ms"])


def creation(steps, links, origin, interval=None):
    """Find the observed four consecutive creates. Keep nested spans separate."""
    sizes = [(1024, 736), (960, 540), (960, 540), (32, 32)]
    calls = [s for s in steps if s["stage"] == "backbuffer"]
    found = []
    for j in range(len(calls) - 3):
        block = calls[j:j+4]
        if ([(r["info"], r["aux"]) for r in block] == sizes and
                len({(r["pid"], r["tid"]) for r in block}) == 1 and
                all(x["b"] <= y["a"] for x, y in zip(block, block[1:]))):
            found.append(block)
    if len(found) > 1:
        raise ValueError("multiple matching creation bursts")
    mode = {s["aux"] & 3 for s in steps if s["stage"] == "queue-blob-path"}
    if len(mode) > 1:
        raise ValueError("mixed resource queue modes")
    record = dict(mode=next(iter(mode), None), burst=len(found), first=None,
                  last=None, create_ms=None, first_vp_ms=None, ddi_end_ms=None,
                  vp_lead_ms=None, same_thread=None, bind_notifications=None,
                  inside_dxgi_gap=None, inside_dxgi_gap_ms=None, vp_to_dxgi_ms=None)
    if found:
        block, = found
        r = block[0]
        record.update(first=r["a"], last=block[-1]["b"],
                      create_ms=sum(x["duration"] for x in block),
                      bind_notifications=sum(bool(s["aux"] & 256) for s in steps
                                             if s["stage"] == "queue-blob-path"
                                             and r["a"] <= s["a"] <= block[-1]["b"]))
        if interval:
            left, right = interval["dxgi_return"], interval["dxgi_b"]
            hits = [u for u in block if u["tid"] == interval["edge_tid"]
                    and u["pid"] == interval["edge_pid"] and u["a"] < right and u["b"] > left]
            record.update(inside_dxgi_gap=len(hits), inside_dxgi_gap_ms=sum(
                min(right, u["b"]) - max(left, u["a"]) for u in hits))
        vp = next((x for x in links if x["pid"] == r["pid"] and
                   x["vp_start_us"] >= origin + r["a"] * 1000), None)
        if vp and vp["vp_start_us"] - origin < 1_000_000:
            ms = (vp["vp_start_us"] - origin) / 1000
            if interval:
                record["vp_to_dxgi_ms"] = interval["dxgi_b"] - ms
            record.update(first_vp_ms=ms, ddi_end_ms=(vp["end_us"]-origin)/1000,
                          vp_lead_ms=vp["end_to_vp_us"]/1000,
                          same_thread=any(s["stage"] == "processor" and s["tid"] == r["tid"]
                                          and s["pid"] == r["pid"] and s["a"] == ms
                                          for s in steps))
    return record


def edge_call(logged, a, b):
    """The preceding return separates Present duration from inter-call time."""
    seq = [r for r in logged if r["source"] == "edge" and a <= r["ms"] <= b]
    if (len(seq) != 3 or seq[0]["id"] not in (42, 55)
            or seq[1]["id"] != seq[0]["id"] + 1 or seq[2]["id"] not in (42, 55)
            or len({(r["pid"], r["tid"]) for r in seq}) != 1):
        raise ValueError("missing or ambiguous DXGI pair")
    return dict(edge_tid=seq[0]["tid"], dxgi_return=seq[1]["ms"],
                call_ms=seq[1]["ms"]-a, inter_call_ms=b-seq[1]["ms"])


def nominal(video_rows, logged, present, raf):
    """Fixed 6..10 nominal source slots. Independent of the longest rVFC gap.

    Estimate media time zero from the first observed presentation and PTS.
    A missing callback does not select the alignment of the other stages.
    All comparisons here are in guest time. No host timestamp is used.
    """
    first = video_rows[0]
    zero = first["presentation"] - first["pts"] * 1000 / 60
    start, end = zero + 100, zero + 1000 / 6
    result = dict(nominal_start=start, nominal_end=end)
    dxgi = [r for r in logged if r["source"] == "edge" and r["id"] in (42, 55)]
    if len({r["pid"] for r in dxgi}) != 1:
        raise ValueError("expected one active Edge DXGI process")
    result["edge_pid"] = dxgi[0]["pid"]
    for name, t in (("raf", [r["ms"] for r in raf]),
                    ("dxgi", [r["ms"] for r in dxgi]),
                    ("schedule", [r["ms"] for r in logged if r["id"] == 15]),
                    ("surface", [r["ms"] for r in logged if r["id"] == 196]),
                    ("entry", [r["entry"] for r in present])):
        result.update(stat_interval(name, t, start, end))
    result.update(edge_call(logged, result["dxgi_a"], result["dxgi_b"]))
    a, b = result["entry_a"], result["entry_b"]
    prev = next(r for r in present if r["entry"] == a)
    following = next(r for r in present if r["entry"] == b)
    result["wait_ms"] = prev["complete"] - prev["armed"]
    result["driver_ms"] = prev["returned"] - a
    result["outside_ms"] = b - prev["returned"]
    result["next_wait_ms"] = following["complete"] - following["armed"]
    result["lead_ms"] = a - result["dxgi_a"]
    result["schedules_between"] = sum(r["id"] == 15 and a < r["ms"] < b
                                      for r in logged)
    result["surfaces_between"] = sum(r["id"] == 196 and a < r["ms"] < b
                                     for r in logged)
    surfaces = [r["ms"] for r in logged if r["id"] == 196 and a < r["ms"] <= b]
    result["first_update_ms"] = (min(surfaces)-a) if surfaces else None
    result["early_schedules"] = sum(r["id"] == 15 and a < r["ms"] < min(surfaces)
                                     for r in logged) if surfaces else None
    return result


def analyze(base, key, driver, events, output):
    raw = base / "raw" / key
    page = json.loads((raw / "page.json").read_bytes())
    shift, error = page_offset(page["anchors"])
    if len(page["runs"]) != 2:
        raise ValueError("expected both plays")
    hz, dwm = driver[0]["hz"], driver[0]["pid"]
    serial = (raw / ("venus-short-" + key + ".com")).read_text(errors="replace")
    pids = edge_processes(serial, key)
    offsets = present_clock.markers((raw / "clock-sync").read_text(), hz)
    avt = []
    for path in raw.glob("*.avt"):
        from venus_timeline import events as decode_events
        avt.extend(decode_events(path.read_bytes()))
    if ("EVQ_ONSET_TRACE 1" in serial) != bool(avt):
        raise ValueError("missing or unexpected decoder recording")
    for i, run in enumerate(page["runs"], 1):
        if not run["ended"] or run["total"] != 360 or run["duration"] != 6:
            raise ValueError("unexpected video or incomplete playback")
        origin = shift + run["playMs"] * 1000
        video_rows, summary = video(run)
        detail(key, i, output["video"], video_rows)
        canvas, content = canvas_window(base, key, i, origin + min(offsets))
        summary.update(content, clock_error_ms=error/1000, serial_spread_ms=(max(offsets)-min(offsets))/1000)
        detail(key, i, output["canvas"], canvas)
        raf = [dict(ms=now-run["playMs"], timestamp=ts-run["playMs"], position=pos*1000,
                    total=total, drops=drops, ready=ready)
               for ts, now, pos, total, drops, ready in run["onset"]]
        detail(key, i, output["raf"], raf)
        logged = window(events, pids, dwm, hz, origin)
        detail(key, i, output["events"],
               [{"event_id" if k == "id" else k: v for k, v in row.items()}
                for row in logged])
        present = []
        for row in driver:
            times = {k: (row[k]*1e6/hz-origin)/1000 for k in present_clock.FIELDS}
            if -100 <= times["entry"] < 1100:
                present.append(dict(fence=row["fence"], **times))
        detail(key, i, output["present"], present)
        summary.update(nominal(video_rows, logged, present, raf))
        if avt:
            stages = [dict(stage=r["stage"], pid=r["pid"], tid=r["thread"], seq=r["seq"],
                           session=r["session"], view=r["view"], info=r["info"], aux=r["aux"],
                           a=(r["start"]-origin)/1000,
                           b=(r["end"]-origin)/1000, duration=r["us"]/1000)
                      for r in avt if -100000 <= r["start"]-origin <= 1100000]
            if not stages:
                raise ValueError("AV1 clock mismatch")
            if any(r["pid"] not in pids for r in stages):
                raise ValueError("unexpected AV1 producer")
            from venus_timeline import consumers
            detail(key, i, output["stages"], stages)
            detail(key, i, output["creation"], [creation(stages, consumers(avt), origin, summary)])
        detail(key, i, output["summary"], [summary])


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("base", type=Path)
    cli.add_argument("output", type=Path)
    cli.add_argument("keys", nargs="+")
    args = cli.parse_args()
    if len(set(args.keys)) != len(args.keys) or not all(k.isdecimal() for k in args.keys):
        cli.error("use distinct numeric launch IDs")
    driver = present_clock.load_events(args.base / "meta/presents.csv")
    events = read_events(args.base / "meta/events.csv")
    output = {name: [] for name in ("summary", "video", "raf", "events", "present", "canvas", "stages", "creation")}
    for key in args.keys:
        analyze(args.base, key, driver, events, output)
    args.output.mkdir(parents=True, exist_ok=False)
    for name, data in output.items():
        if data:
            with (args.output / (name + ".csv")).open("x", newline="") as f:
                writer = csv.DictWriter(f, data[0])
                writer.writeheader()
                for row in data:
                    writer.writerow({k: round(v, 5) if isinstance(v, float) else v
                                     for k, v in row.items()})


if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    main()
