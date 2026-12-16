"""Measure the mapped-read tail left after the destination lock returns.

This is an observed time relationship, not a CPU sleep or GPU execution timer.
Only emit complete and unambiguous joins from a single Present and copy job.
"""
from collections import defaultdict
from pathlib import Path
import sys

from composition_handoff import read_rows
from handoff_stages import cover
from window_chain import write


def one(rows):
    candidates = list(rows)
    return candidates[0] if len(candidates) == 1 else None


def link(events, job):
    def inside(e, span):
        return span["a"] <= e["a"] <= e["b"] <= span["b"]

    own = [e for e in events if e["pid"] == job["pid"]]
    tid = job["tid"]
    present = one(e for e in own if e["stage"] == "present" and
                  e["tid"] == tid and inside(job, e))
    if not present:
        return None
    fallback = one(e for e in own if e["stage"] == "producer-fallback" and
                   e["tid"] == tid and inside(e, present) and e["b"] <= job["a"])
    nested = [e for e in own if e["seq"] == job["seq"] and inside(e, job)]
    same = [e for e in nested if (e["info"], e["aux"]) == (job["info"], job["aux"])]
    lock = one(e for e in same if e["stage"] == "blt-lock" and e["tid"] == tid)
    mapped = one(e for e in same if e["stage"] == "blt-wait")
    if not fallback or not lock or lock["session"] != 1 or not mapped:
        return None
    copy = one(e for e in nested if e["stage"] == "blt-copy" and
               e["tid"] == mapped["tid"] and e["aux"] == 4 * job["info"] * job["aux"]
               and e["a"] >= max(mapped["b"], lock["b"]))
    if not copy:
        return None
    # window_publish.inc reports 'why' in info and the input flags in aux.
    flags = fallback["aux"]
    return dict(pid=job["pid"], tid=tid, worker=mapped["tid"], seq=job["seq"],
                other_thread=int(mapped["tid"] != tid), present_flags=present["info"],
                reason=fallback["info"], flags=flags, simple=flags & 1, shared=flags >> 1 & 1,
                companion=flags >> 2 & 1, opened=flags >> 3 & 1,
                source=job["b"]-job["a"], lock_done=lock["b"]-job["a"],
                map_start=mapped["a"]-job["a"], map_done=mapped["b"]-job["a"],
                map_after_lock=cover([(mapped["a"],mapped["b"])],lock["b"],job["b"]),
                map_to_return=job["b"]-mapped["b"], copy_end=copy["b"]-job["a"])


def analyze(history, current, stages, dest):
    groups = defaultdict(list)
    for root in (history, current):
        for r in read_rows(root / "aligned/stages.csv"):
            groups[r["id"], r["play"]].append(r)
    out = []
    for cut in read_rows(stages):
        if cut["phase"] == "commit":
            continue  # Already included in the full current interval.
        events = groups[cut["id"], cut["play"]]
        for e in events:
            if (e["pid"], e["tid"]) != (cut["pid"], cut["tid"]):
                continue
            if (e["stage"], e["info"], e["aux"]) != ("blt-source", 32, 32):
                continue
            if not cut["start"] <= e["a"] <= e["b"] <= cut["end"]:
                continue
            row = link(events, e)
            if row:
                out.append(dict(phase=cut["phase"], id=cut["id"], play=cut["play"], **row))
    write(dest, out)


if __name__ == "__main__":
    analyze(*map(Path, sys.argv[1:]))
