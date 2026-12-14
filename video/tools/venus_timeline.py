"""Correlate diagnostic D3D11 wall-clock intervals with a 25fps page's rVFC.
No interval overlap implies causality. Intervals can nest; never sum stages.
"""
import argparse
import csv
import json
import pathlib
import struct

OFFSET = 8192
HEADER = struct.Struct("<8sII")
EVENT = struct.Struct("<QQ8I")
LIMIT = (1024 * 1024 - OFFSET - HEADER.size) // EVENT.size
STAGES = ("", "submit", "realize", "queue", "fence", "upload", "processor",
          "gpu-copy", "direct", "output", "wait-graphics", "retire",
          "texture", "error", "vp-create", "end", "present", "input-view",
          "vp-direct", "ready", "decoder", "session-reuse", "pool-reuse",
          "complete", "texture-ready", "publish", "input-reuse", "blt-map",
          "blt-copy", "blt-allocate", "ready-signal", "input-grow", "output-size",
          "plane-view", "plane-bind", "plane-copy", "plane-allocate",
          "blt-submit", "blt-source", "backbuffer", "companion", "blt-lock",
          "blt-wait", "blt-fallback", "spare-prepare", "spare-hit", "spare-miss", "vp-warm", "vp-prepare",
          "window-image", "window-export", "window-allocate", "window-resident",
          "blt-signal", "blt-poll", "blt-retry", "window-hint",
          "map-sync-cs", "map-resource", "map-wait-gpu", "cs-copy",
          "cs-graphics", "cs-pipeline", "vk-pipeline", "map-flush",
          "cs-instance-lock", "cs-instance", "cs-base", "cs-vs", "cs-fs",
          "cs-library-lock", "cs-library-compile", "cs-shaders", "cs-vk-vs", "cs-vk-fs",
          "cs-ready-vs", "cs-ready-fs",
          "stage-create", "stage-copy", "stage-map", "stage-unmap", "stage-map-failed",
          "video-submit", "km-lock", "km-present", "slot-submit", "slot-written",
          "slot-wait", "slot-published", "slot-fallback", "frame-submit", "frame-written",
          "frame-return", "frame-consumed", "frame-fallback", "frame-fence", "frame-route", "frame-extent", "frame-queued", "frame-wake",
          "pool-lease", "pre-present", "pre-render", "pre-match", "pre-copy",
          "post-present", "post-render", "post-match", "post-copy",
          "relock-present", "relock-render", "relock-match", "relock-copy",
          "pool-return", "probe-error", "pool-written", "os-wait", "os-signal", "os-write", "os-error", "os-marker",
          "image-bounds", "image-marker", "image-verified",
          "producer-submit", "producer-wait", "producer-done", "producer-signal",
          "producer-return", "producer-reserved", "producer-fallback", "producer-area", "producer-coverage",
          "producer-flush-event",
          "export-handle", "export-query", "export-open", "export-info", "export-close",
          "export-layout", "export-layout-call", "resident-request", "resident-paging",
          "layout-prefetch", "layout-consume")
FIELDS = ("start", "end", "kind", "pid", "thread", "session", "seq", "view", "info", "aux")


def events(data):
    if len(data) < HEADER.size:
        raise ValueError("missing trace header")
    magic, count, lost = HEADER.unpack_from(data)
    if magic != b"EVQAVT01" or count > LIMIT or lost or len(data) < HEADER.size + count * EVENT.size:
        raise ValueError("bad, overflowing or incomplete trace")
    result = []
    for i in range(count):
        row = dict(zip(FIELDS, EVENT.unpack_from(data, HEADER.size + i * EVENT.size)))
        if not (0 < row["kind"] < len(STAGES) and 0 < row["start"] <= row["end"] and row["pid"]):
            raise ValueError(f"invalid or incomplete event {i}")
        row.update(stage=STAGES[row["kind"]], us=row["end"] - row["start"])
        result.append(row)
    return sorted(result, key=lambda x: x["start"])


LINKS = ("pid", "session", "seq", "view", "layer", "end_us", "vp_start_us", "end_to_vp_us", "vp_us")


def consumers(rows):
    """Match a VP read with the last completed write to its exact NV12 layer.

    The DDI records single-mip NV12 decoder outputs. Sequence numbers identify
    decode submissions, never media PTS. One layer can be read multiple times.
    """
    pending = sorted((r for r in rows if r["stage"] in ("end", "upload") and r["view"]),
                     key=lambda r: r["end"])
    latest = {}
    result = []
    index = 0
    for r in sorted(rows, key=lambda v: v["start"]):
        if r["stage"] != "processor" or not r["view"] or not r["aux"] or r["info"]:
            continue
        while index < len(pending) and pending[index]["end"] <= r["start"]:
            w = pending[index]
            latest[(w["pid"], w["view"], w["info"])] = w
            index += 1
        layer = r["aux"] - 1
        w = latest.get((r["pid"], r["view"], layer))
        if w:
            result.append(dict(pid=w["pid"], session=w["session"], seq=w["seq"],
                               view=w["view"], layer=layer, end_us=w["end"],
                               vp_start_us=r["start"], end_to_vp_us=r["start"] - w["end"],
                               vp_us=r["us"]))
    return result


def clock(run):
    # Midpoint estimator. Report half RTT as uncertainty, not a correction
    # to decode time. performance.now(), callback now, and /clock are guest clocks.
    sample = [(round((end - start) * 500), round(qpc - (start + end) * 500))
              for start, qpc, end in run.get("anchors", []) if 0 <= start <= end and qpc > 0]
    if not sample:
        raise ValueError("no paired guest clock samples")
    return min(sample)


def align(run, rows):
    error, offset = clock(run)
    result = []
    for a, b in zip(run["frames"], run["frames"][1:]):
        delta = (b[1] - a[1]) * 25
        if b[2] - a[2] != 1 or round(delta) < 2 or abs(round(delta) - delta) > .05:
            continue
        start = offset + round(a[0] * 1000)
        end = offset + round(b[0] * 1000)
        overlaps = {}
        for ev in rows:
            if ev["start"] >= end:
                break
            dt = min(end, ev["end"]) - max(start, ev["start"])
            if dt > 0:
                overlaps[ev["stage"]] = max(dt, overlaps.get(ev["stage"], 0))
        result.append(dict(media_s=b[1], missed=round(delta) - 1, wall_us=end - start,
                           start_us=start, end_us=end, anchor_half_rtt_us=error, overlap_us=overlaps))
    return result


def stats(values):
    v = sorted(values)
    return {"count": len(v), "p50_us": v[(len(v) - 1) // 2], "p95_us": v[(len(v) * 95 - 1) // 100],
            "max_us": v[-1], "first_us": values[0]}


def destination_cost(selection, enclosing, rows):
    """Account for destination calls extending beyond Map completion.

    In lazy window paths session=2 tags a KMD allocation. Other allocation
    events include staging setup. Sequence IDs are per-device and view can
    be zero. Require one enclosing present and one corresponding map.
    """
    result = dict(count=0, total_us=0, matched=0, after_map_us=0,
                  after_map_count=0, by_size={})
    maps = [m for m in rows if m["stage"] == "blt-map"]
    for r in selection:
        if r["stage"] != "blt-allocate" or r["session"] != 2:
            continue
        size = f'{r["info"]}x{r["aux"]}'
        sizes = result["by_size"]
        sizes[size] = sizes.get(size, 0) + 1
        result["count"] += 1
        result["total_us"] += r["us"]
        parents = [p for p in enclosing if p["pid"] == r["pid"] and
                   p["thread"] == r["thread"] and
                   p["start"] <= r["start"] and r["end"] <= p["end"]]
        if len(parents) != 1:
            continue
        p = parents[0]
        matching = [m for m in maps if m["pid"] == r["pid"] and
                    m["view"] == r["view"] and m["seq"] == r["seq"] and
                    p["start"] <= m["start"] <= r["start"] and m["end"] <= p["end"]]
        if len(matching) == 1:
            tail = max(0, r["end"] - max(r["start"], matching[0]["end"]))
            result["matched"] += 1
            result["after_map_us"] += tail
            result["after_map_count"] += int(tail > 0)
    return result


def window_transfers(selection, enclosing, rows):
    """Pair submission and Map under one Present. Never assume a fixed video size.

    Match the process, sequence, view, dimensions and enclosing interval.
    A worker can run Map on a different thread. Reject ambiguous nested
    events instead of pairing them by proximity or by sequence alone.
    """
    result = dict(unmatched=0, by_size={})
    waits, fences = {}, {}
    for e in rows:
        if e["stage"] in ("blt-signal", "blt-poll", "blt-retry"):
            key = tuple(e[k] for k in ("pid", "seq", "view", "info", "aux", "thread"))
            fences.setdefault(key, []).append(e)
        if e["stage"] == "blt-wait":
            key = tuple(e[k] for k in ("pid", "seq", "view", "info", "aux"))
            waits.setdefault(key, []).append(e)
    for event in sorted(selection, key=lambda r: r["start"]):
        if event["stage"] != "blt-submit":
            continue
        parents = [p for p in enclosing if p["pid"] == event["pid"] and
                   p["thread"] == event["thread"] and
                   p["start"] <= event["start"] <= event["end"] <= p["end"]]
        if len(parents) != 1:
            result["unmatched"] += 1
            continue
        parent = parents[0]
        key = tuple(event[k] for k in ("pid", "seq", "view", "info", "aux"))
        candidates = [w for w in waits.get(key, ())
                      if event["end"] <= w["start"] <= w["end"] <= parent["end"]]
        if len(candidates) != 1:
            result["unmatched"] += 1
            continue
        wait = candidates[0]
        size = f'{event["info"]}x{event["aux"]}'
        # A fence marker belongs to this submission only if it is on the
        # originating thread and the signal, poll and optional retry are
        # respectively nested in Copy, before Map and within Map.
        flags = {}
        markers = [e for e in fences.get(key + (event["thread"],), ())
                   if event["start"] <= e["start"] <= e["end"] <= wait["end"]]
        if markers:
            signals = [e for e in markers if e["stage"] == "blt-signal" and e["end"] <= event["end"]]
            polls = [e for e in markers if e["stage"] == "blt-poll"
                     and event["end"] <= e["start"] <= e["end"] <= wait["start"]]
            retries = [e for e in markers if e["stage"] == "blt-retry" and e["start"] >= wait["start"]]
            if (len(signals) != 1 or signals[0]["session"] not in (0, 1)
                    or len(polls) != signals[0]["session"] or len(retries) > 1
                    or len(markers) != 1 + len(polls) + len(retries)
                    or (polls and (polls[0]["session"] > 2 or event["thread"] != wait["thread"]))
                    or (retries and (not polls or polls[0]["session"] != 1))):
                result["unmatched"] += 1
                continue
            state = ("pending", "complete", "removed")[polls[0]["session"]] if polls else "unavailable"
            flags = dict(fence=state, signal_us=signals[0]["us"], retry=bool(retries),
                         query_us=polls[0]["us"] if polls else None)
        result["by_size"].setdefault(size, []).append(dict(**flags,
            start_us=event["start"], submit_us=event["us"],
            before_map_us=wait["start"] - event["end"],
            map_us=wait["us"], present_us=parent["us"],
            explicit=bool(event["session"]), worker=event["thread"] != wait["thread"]))
    return result


def backbuffer_cost(selection, rows):
    """Decompose allocation calls for the same non-primary present resource.

    Window IDs are per-process. A primary (or pre-v85 trace) has no ID.
    A fast spare bypasses texture creation, not export or KMD registration.
    """
    stages = ("window-image", "window-export", "window-allocate", "window-resident")
    by_id = {}
    for e in rows:
        if e["stage"] in stages:
            by_id.setdefault((e["pid"], e["seq"]), []).append(e)
    result = []
    for p in selection:
        if p["stage"] != "backbuffer" or not p["seq"]:
            continue
        children = sorted(by_id.get((p["pid"], p["seq"]), ()), key=lambda x: x["start"])
        item = dict(start_us=p["start"], pid=p["pid"], thread=p["thread"], seq=p["seq"],
                    width=p["info"], height=p["aux"], total_us=p["us"], companion=bool(p["session"]))
        # Reject missing, ambiguous, overlapping, wrong-thread or partial calls.
        cursor = p["start"]
        valid = tuple(c["stage"] for c in children) == stages
        for c in children:
            valid &= (c["thread"] == p["thread"] and p["info"] == c["info"] and
                      p["aux"] == c["aux"] and cursor <= c["start"] <= c["end"] <= p["end"])
            cursor = c["end"]
        item["matched"] = valid
        if valid:
            item["success"] = all(c["session"] == 1 for c in children)
            item["reused"] = bool(children[0]["view"])
            item["cost_us"] = {c["stage"]: c["us"] for c in children}
            item["other_us"] = p["us"] - sum(item["cost_us"].values())
        result.append(item)
    return result


def union_us(intervals):
    """Length of a union of nonnegative, already clipped intervals."""
    tail, total = 0, 0
    for a, b in sorted(intervals):
        total += max(0, b - max(a, tail))
        tail = max(tail, b)
    return total


def handoff_surfaces(calls, rows, pid, start, end):
    """Break down the caller’s switch window without charging its workers twice."""
    # Attribute a Present only through a unique submission and matching
    # readback. Worker Map can overlap allocation; it is a subset of the
    # Present interval, never another cost to add to the presenting thread.
    presents = [e for e in calls if e["stage"] == "present"]
    parts, unmatched = {}, 0
    children = []
    if presents:
        # Include children outside the window when their parent straddles
        # a boundary. Only time inside the window is charged.
        left = min(p["start"] for p in presents)
        right = max(p["end"] for p in presents)
        children = [e for e in rows if e["pid"] == pid
                    and e["stage"] in ("blt-submit", "blt-wait", "blt-copy")
                    and left <= e["start"] <= e["end"] <= right]

    def item(e):
        key = f'{e["info"]}x{e["aux"]}'
        return parts.setdefault(key, dict(backbuffer=[], present=[], wait=[], copy=[],
                                          presents=0, workers=0))

    def clip(e):
        a = max(start, min(end, e["start"]))
        return a, max(a, min(end, e["end"]))

    for create in calls:
        if create["stage"] == "backbuffer":
            item(create)["backbuffer"].append(clip(create))
    for p in presents:
        group = [e for e in children if p["start"] <= e["start"] and e["end"] <= p["end"]]
        submits = [e for e in group if e["stage"] == "blt-submit" and e["thread"] == p["thread"]]
        if len(submits) != 1:
            unmatched += 1
            continue
        sub = submits[0]
        if sum(q["start"] <= sub["start"] and sub["end"] <= q["end"] for q in presents) != 1:
            unmatched += 1
            continue
        readback = [e for e in group if sub["end"] <= e["start"]
                    and e["seq"] == sub["seq"] and e["view"] == sub["view"]]
        waits = [e for e in readback if e["stage"] == "blt-wait"
                 and e["info"] == sub["info"] and e["aux"] == sub["aux"]]
        copies = [e for e in readback if e["stage"] == "blt-copy"
                  and e["aux"] == 4 * sub["info"] * sub["aux"]]
        if (len(waits) != 1 or len(copies) != 1 or waits[0]["end"] > copies[0]["start"]
                or waits[0]["thread"] != copies[0]["thread"]):
            unmatched += 1
            continue
        dst = item(sub)
        dst["presents"] += 1
        dst["workers"] += int(waits[0]["thread"] != p["thread"])
        for key, e in (("present", p), ("wait", waits[0]), ("copy", copies[0])):
            dst[key].append(clip(e))
    sizes = {}
    for size, times in parts.items():
        result = {kind + "_us": union_us(times[kind])
                  for kind in ("backbuffer", "present", "wait", "copy")}
        sizes[size] = dict(result, covered_us=union_us(times["backbuffer"] + times["present"]),
                           presents=times["presents"], workers=times["workers"])
    return sizes, unmatched


def handoff_cost(selection, rows, lo, hi):
    """Measure the presenting thread around its first VideoProcessor call.

    One 25 fps frame before and two after. Only top-level backbuffer and
    present intervals on that thread contribute. Clip, then merge so that
    nested calls, including worker Map and companion setup, never add time.
    """
    first = min((e for e in selection if e["stage"] == "processor"),
                key=lambda e: e["start"], default=None)
    if first is None:
        return None
    start, end = max(lo, first["start"] - 40000), min(hi, first["start"] + 80000)
    bands = {"backbuffer": [], "present": []}
    calls = [e for e in rows if e["pid"] == first["pid"] and e["thread"] == first["thread"]
             and e["stage"] in bands and e["start"] < end and start < e["end"]]
    for e in calls:
        a, b = max(start, e["start"]), min(end, e["end"])
        if b > a:
            bands[e["stage"]].append((a, b))

    sizes, unmatched = handoff_surfaces(calls, rows, first["pid"], start, end)
    return dict(first_processor_us=first["start"] - lo, start_us=start, end_us=end,
                thread=first["thread"], pid=first["pid"],
                surfaces=sizes, unmatched_surfaces=unmatched,
                backbuffer_us=union_us(bands["backbuffer"]),
                present_us=union_us(bands["present"]),
                covered_us=union_us(bands["backbuffer"] + bands["present"]))


def startup(run, rows):
    """Calls starting in the first wall-clock second after play(), not media time.

    A map is attributed only to a unique enclosing present in that process.
    Include presents that started before the window for attribution only.
    """
    error, offset = clock(run)
    lo = offset + round(run["playMs"] * 1000)
    hi = lo + 1000000
    selection = [r for r in rows if lo <= r["start"] < hi]
    enclosing = [r for r in rows if r["stage"] == "present" and
                 r["start"] < hi and r["end"] >= lo]
    threads = dict(caller=0, worker=0, unknown=0)
    for m in selection:
        if m["stage"] != "blt-map":
            continue
        parents = [p for p in enclosing if p["pid"] == m["pid"] and
                   p["start"] <= m["start"] and p["end"] >= m["end"]]
        if len(parents) != 1:
            threads["unknown"] += 1
        else:
            threads["caller" if parents[0]["thread"] == m["thread"] else "worker"] += 1
    alloc = [r for r in selection if r["stage"] == "plane-allocate"]
    result = dict(start_us=lo, anchor_half_rtt_us=error, map_threads=threads,
                  destination=destination_cost(selection, enclosing, rows),
                  plane_layers=[r["info"] for r in alloc],
                  plane_allocate_us=sum(r["us"] for r in alloc))
    result["window_costs"] = backbuffer_cost(selection, rows)
    result["handoff"] = handoff_cost(selection, rows, lo, hi)
    result["early_plane_arrays"] = sum(r["session"] == 1 for r in alloc)
    result["view_plane_arrays"] = sum(r["session"] == 2 for r in alloc)
    result["pipeline_hints"] = [
        dict(phase=r["seq"], status=r["info"], cpu_us=r["aux"], session=r["session"])
        for r in selection if r["stage"] == "vp-prepare"]
    if any(r["kind"] >= 37 for r in selection):
        result["transfers"] = window_transfers(selection, enclosing, rows)
        result["private_source"] = sum(r["stage"] == "blt-source" and r["session"] == 1
                                       for r in selection)
        for stage in STAGES[37:]:
            durations = [r["us"] for r in selection if r["stage"] == stage]
            result[stage] = stats(durations) if durations else {"count": 0}
    for stage in ("present", "blt-map", "blt-copy", "plane-bind", "plane-copy"):
        durations = [r["us"] for r in selection if r["stage"] == stage]
        result[stage] = stats(durations) if durations else {"count": 0}
    return result


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("trace", type=pathlib.Path, help="trace region beginning at BAR offset 8192")
    ap.add_argument("--page", type=pathlib.Path, help="diagnostic page JSON with /clock anchors")
    ap.add_argument("--csv", type=pathlib.Path)
    ap.add_argument("--links", type=pathlib.Path, help="per-layer EndFrame to VP input matches")
    args = ap.parse_args()
    rows = events(args.trace.read_bytes())
    if not rows:
        raise ValueError("empty trace")
    summary = {}
    for pid in sorted({e["pid"] for e in rows}):
        group = [e for e in rows if e["pid"] == pid]
        summary[pid] = {k: stats([e["us"] for e in group if e["stage"] == k])
                        for k in sorted({e["stage"] for e in group})}
    if args.page:
        page = json.loads(args.page.read_text(encoding="utf-8"))
        summary["runs"] = [{"index": r["index"], "quality_drops": r["dropped"],
                            "anchor": clock(r), "gaps": align(r, rows)} for r in page["runs"]]
        for run, report in zip(page["runs"], summary["runs"]):
            if "playMs" in run:
                report["startup"] = startup(run, rows)
    if args.csv:
        with args.csv.open("w", newline="", encoding="utf-8") as out:
            writer = csv.DictWriter(out, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)
    if args.links:
        with args.links.open("w", newline="", encoding="utf-8") as out:
            writer = csv.DictWriter(out, fieldnames=LINKS)
            writer.writeheader()
            writer.writerows(consumers(rows))
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
