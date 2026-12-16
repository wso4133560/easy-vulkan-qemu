"""Identify resource lifetimes, independently of the nearest display timestamp.

Private EVQ window-chain build only. All times are milliseconds from play().
A DDI draw with an SRV bound is not an observation of physical scanout.
"""
from collections import defaultdict
import argparse
import csv
import json
from pathlib import Path

import onset_clock
import present_clock


def link(events, producers, compositor):
    """Only join a unique tagged export and draws/copies after a successful open."""
    exports = {}
    timeline = defaultdict(list)
    for r in sorted(events, key=lambda rec: rec["b"]):
        if not r["key"]:
            continue
        key = r["key"]
        if r["kind"] == 1 and r["pid"] in producers:
            if key in exports:
                raise ValueError("non-unique export tag")
            exports[key] = r
        if r["pid"] in producers or r["pid"] == compositor:
            timeline[key].append(r)
    rows = []
    for key, e in exports.items():
        opened = None
        opened_now = False
        first_read = None
        submit = other = None
        for r in timeline[key]:
            if r['b'] < e['b']:
                continue
            if (r["width"], r["height"]) != (e["width"], e["height"]):
                raise ValueError("inconsistent tagged extent")
            if r["pid"] == e["pid"]:
                if r["kind"] == 3 and submit is None:
                    submit = r
                if r["kind"] == 7 and other is None:
                    other = r
            if r["pid"] != compositor:
                continue
            if r["kind"] == 2:
                # Tags do not distinguish two simultaneous DWM wrappers. If
                # reopened after close, time the open active at the first use.
                if opened_now:
                    raise ValueError("ambiguous concurrent opens")
                if first_read is None:
                    opened = r
                opened_now = True
            if r["kind"] == 9:
                opened_now = False
            if r["kind"] in (5, 6) and opened_now and first_read is None:
                first_read = r
        rows.append(dict(seq=e["seq"], pid=e["pid"], key=str(key), width=e["width"],
                         height=e["height"], export=e["b"],
                         submit_start=submit["a"] if submit else None,
                         submit=submit["b"] if submit else None,
                         other_blt=other["b"] if other else None,
                         open_start=opened["a"] if opened else None,
                         open=opened["b"] if opened else None,
                         read=first_read["b"] if first_read else None,
                         read_kind=first_read["kind"] if first_read else None))
    return rows

def load(path):
    with path.open(newline="") as stream:
        return [{k: int(v) for k, v in row.items()} for row in csv.DictReader(stream)]


def write(path, rows):
    if not rows:
        raise ValueError("no evidence for " + path.name)
    with path.open("w", newline="", encoding="utf8") as stream:
        out = csv.DictWriter(stream, fieldnames=rows[0])
        out.writeheader()
        for row in rows:
            out.writerow({k: round(v, 5) if isinstance(v, float) else v for k, v in row.items()})


def interval(rows, origin, hz, producers, dwm):
    results = []
    for row in rows:
        if row["pid"] not in producers | {dwm}:
            continue
        a = (row["start"] * 1e6 / hz - origin) / 1000
        b = (row["end"] * 1e6 / hz - origin) / 1000
        if not -100 < b < 1100:
            continue
        if hz != row["hz"] or a > b or row["kind"] not in range(1, 10):
            raise ValueError("inconsistent resource clock")
        results.append(dict(row, a=a, b=b))
    return results


def order(rows, mode, present):
    """Anchor to the first large request, not to the largest gap in that arm."""
    big = [e for e in rows if (e["width"], e["height"]) == (1024, 736)]
    video = [e for e in rows if (e["width"], e["height"]) == (960, 540)]
    if not big or not video:
        raise ValueError("missing surface group")
    start = big[0]["create"]
    held = [e for e in rows if e["hold_start"] is not None]
    index = {"control": 0, "first": 1, "second": 2}[mode]
    if len(held) != int(bool(index)) or (index and held[0] != big[index-1]):
        raise ValueError("wrong or missing intervention")
    on = held[0]["hold_start"] if held else None
    off = held[0]["hold_stop"] if held else None
    def earliest(group, field):
        return min((e[field] for e in group if e[field] is not None), default=None)
    def offset(t):
        return t - start if t is not None else None
    def inside(group, field):
        return sum(on <= e[field] < off for e in group if e[field] is not None) if held else None
    def after(t):
        return min((p for p in present if p >= t), default=None) if t is not None else None
    cursor = max((p for p in present if p < start), default=None)
    sample = earliest(video, "read")
    following = after(sample)
    def windows(group):
        return sum(r["complete"] - r["create"] for r in group)
    return dict(mode=mode, origin=start, large=len(big), video=len(video),
                same_thread=int(len({(e["pid"],e["tid"]) for e in big+video}) == 1),
                hold_ms=off-on if held else 0, held_ordinal=index,
                large_ms=windows(big), video_ms=windows(video),
                first_large_submit=offset(earliest(big,"submit")),
                first_large_open=offset(earliest(big,"open")),
                first_large_read=offset(earliest(big,"read")),
                video_submit=offset(earliest(video,"submit")),
                video_open=offset(earliest(video,"open")),
                video_read=offset(sample),
                large_reads=sum(r["read"] is not None for r in big),
                video_reads=sum(r["read"] is not None for r in video),
                next_large_start=offset(big[1]["create"]) if len(big)>1 else None,
                read_before_second_end=int(sample < big[1]["complete"]) if sample and len(big)>1 else None,
                large_read_in_hold=inside(big,"read"), video_read_in_hold=inside(video,"read"),
                video_open_in_hold=inside(video,"open"),
                primary_in_hold=sum(on <= p < off for p in present) if held else None,
                previous_primary=offset(cursor), next_primary=offset(after(start)),
                primary_after_video_read=offset(following),
                primary_gap=(after(start)-cursor) if cursor is not None and after(start) is not None else None)


def analyze(base, clocks, dest, keys):
    dest.mkdir(exist_ok=True, parents=True)
    driver = present_clock.load_events(base / "meta/presents.csv")
    hz, dwm = driver[0]["hz"], driver[0]["pid"]
    source = load(base / "meta/chain.csv")
    stages = defaultdict(list)
    with (clocks / "stages.csv").open() as stream:
        for row in csv.DictReader(stream):
            if row["stage"] == "backbuffer":
                stages[row["id"], int(row["play"])].append(row)
    output, seen = [], []
    for key in keys:
        raw = base / "raw" / key
        pids = onset_clock.edge_processes(next(raw.glob("*.com")).read_text(errors="ignore"), key)
        page = json.loads((raw / "page.json").read_bytes())
        shift, _ = onset_clock.page_offset(page["anchors"])
        for j, play in enumerate(page["runs"], 1):
            origin = shift + play["playMs"] * 1000
            events = interval(source, origin, hz, pids, dwm)
            seen.extend(dict(id=key, play=j, **event) for event in events)
            marks = {(e["pid"], e["seq"]): e for e in events if e["kind"] == 8}
            created = link(events, pids, dwm)
            index = {(r["pid"], r["seq"]): r for r in created}
            if len(index) != len(created):
                raise ValueError("multiple exports for one backbuffer")
            for call in stages[key, j]:
                tag = int(call["pid"]), int(call["seq"])
                e = index.get(tag)
                if not e:
                    continue
                start, finish = float(call["a"]), float(call["b"])
                if not (start - .01 <= e["export"] <= finish + .01):
                    raise ValueError("export outside corresponding registration")
                if (int(call["info"]), int(call["aux"])) != (e["width"], e["height"]):
                    raise ValueError("export disagrees with creation")
                delay = marks.get(tag)
                output.append(dict(id=key, play=j, create=start, complete=finish, tid=int(call["tid"]),
                                   hold_start=delay["a"] if delay else None,
                                   hold_stop=delay["b"] if delay else None, **e))
    policy = {line.split()[0]: line.split()[-1] for line in
              (base / "meta/capture").read_text().splitlines()}
    paths = []
    with (clocks / "present.csv").open() as f:
        present = list(csv.DictReader(f))
    for key in keys:
        rows = [r for r in output if r["play"] == 1 and r["id"] == key]
        rows.sort(key=lambda r: r["create"])
        times = [float(p["entry"]) for p in present if p["id"] == key and p["play"] == "1"]
        paths.append(dict(id=key, **order(rows, policy[key], times)))
    write(dest / "paths.csv", paths)
    write(dest / "events.csv", seen)
    write(dest / "resources.csv", output)
    print(len(output), "matched exports;", sum(r["open"] is not None for r in output),
          "DWM opens;", sum(r["read"] is not None for r in output), "DDI reads")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("base", "clocks", "dest"):
        parser.add_argument(flag, type=Path)
    parser.add_argument("keys", nargs="+")
    args = parser.parse_args()
    analyze(args.base, args.clocks, args.dest, args.keys)


if __name__ == "__main__":
    main()
