"""Correlate an opt-in EVQAVT01 readback with a calibrated Venus GPU marker.

All wall times returned by analyze() are microseconds. Intervals for the CPU
and GPU can overlap. Queue entry to the first marker includes the caller's
submit cost, previously queued work, and earlier commands in that buffer.
"""
import argparse
import csv
import json
import math
from pathlib import Path
import re

import venus_timeline as vt


def bracket(samples, origin):
    """Intersect publication bounds over +/-150 ms with 100 ppm skew allowance."""
    bounds = []
    for q, before, after in samples:
        delta = abs(q-origin)
        if delta <= 150000 and 0 < before <= after:
            skew = math.ceil(delta/10)  # 100 ppm times microseconds, in ns
            bounds.append((before-q*1000-1000-skew, after-q*1000+skew))
    if len(bounds) < 10:
        raise ValueError("insufficient clock samples")
    lo = max(b[0] for b in bounds)
    hi = min(b[1] for b in bounds)
    if lo > hi or hi-lo > 200000:
        raise ValueError("inconsistent or imprecise clock anchors")
    return (lo+hi)//2, (hi-lo+1)//2, len(bounds)


def calibrate(st):
    ticks = [st[k] for k in ("top","prev","done")]
    if (ticks != sorted(ticks) or not math.isfinite(st["period"]) or
            st["period"] <= 0 or st["error"] < 0 or st["error"] > 250000):
        raise ValueError("invalid timestamps or calibration")
    return tuple(st["cpu"]+round((t-st["gpu"])*st["period"]) for t in ticks)


def overlap(spans, start, end):
    return vt.union_us([(max(a,start),min(b,end)) for a,b in spans
                        if b>start and a<end])


def records(lines, pids, kind):
    for line in lines:
        m = re.search(r'virgl_render_server\[(\d+)\]: vkr: EVQC (\w+) (.*)',line)
        if m and m[1] in pids and m[2]==kind:
            fields = dict(kv.split("=",1) for kv in m[3].split())
            yield {k: (v if k=="op" else float(v) if k=="period" else int(v))
                   for k,v in fields.items()}


def stamp(lines, pids, start, end, margin):
    matches = [s for s in records(lines,pids,"stamp")
               if s["kind"] in (1,2) and start-margin <= s["record"] <= s["submit"] <= end+margin]
    if len(matches) != 1:
        raise ValueError("missing or ambiguous 32x32 readback")
    return matches[0]


def unique(rows, label):
    if len(rows) != 1:
        raise ValueError(f"{label}: expected one event, found {len(rows)}")
    return rows[0]


def library_waits(history, tid, begin, end):
    """Attribute only lock calls nested in a unique, same-thread library lookup."""
    fields = {"cs-vs": "vs_lock_us", "cs-fs": "fs_lock_us", None: "unknown_lock_us"}
    spans = {name: [] for name in fields}
    current = [e for e in history if e["thread"] == tid]
    for lock in current:
        if lock["stage"] != "cs-library-lock":
            continue
        parents = [e["stage"] for e in current if e["stage"] in ("cs-vs", "cs-fs")
                   and e["start"] <= lock["start"] <= lock["end"] <= e["end"]]
        spans[parents[0] if len(parents) == 1 else None].append((lock["start"], lock["end"]))
    return {fields[k]: overlap(v, begin, end) for k, v in spans.items()}


def analyze(data, bar, clocks, lines):
    rows = vt.events(data)
    count = vt.HEADER.unpack_from(data)[1]
    samples = []
    known = set()
    for r in clocks:
        b,i,q,a,z = (int(r[k]) for k in ("bar","index","qpc_us","before_ns","after_ns"))
        if b != bar:
            continue
        if not 0 <= i < count or i in known:
            raise ValueError("invalid clock sample index")
        known.add(i)
        raw = vt.EVENT.unpack_from(data,vt.HEADER.size+i*vt.EVENT.size)
        if q != raw[1]:
            raise ValueError("clock sample does not match trace")
        if raw[2] <= 56:  # diagnostic snapshots 57+ are backdated
            samples.append((q,a,z))
    wait=unique([e for e in rows if e["stage"]=="blt-wait" and
                 (e["info"],e["aux"])==(32,32)],"Map")
    key=("pid","view","seq")
    group=[e for e in rows if all(e[k]==wait[k] for k in key)]
    sub=unique([e for e in group if e["stage"]=="blt-submit" and
                (e["info"],e["aux"])==(32,32) and e["end"]<=wait["start"]],"Copy")
    copy=unique([e for e in group if e["stage"]=="blt-copy" and e["aux"]==4096 and
                 e["thread"]==wait["thread"] and e["start"]>=wait["end"]],"CPU copy")
    present=unique([e for e in rows if e["stage"]=="present" and e["pid"]==sub["pid"]
                    and e["thread"]==sub["thread"] and e["start"]<=sub["start"] and
                    copy["end"]<=e["end"]],"Present")
    q=wait["start"]
    offset,uncertainty,n=bracket(samples,q)
    origin=q*1000+offset
    end=wait["end"]*1000+offset
    pids=set(m[1] for line in lines
             if (m:=re.search(r'virgl_render_server\[(\d+)\]: vkr: VIDEO-EVIDENCE decode_cmds=',line)))
    st=stamp(lines,pids,sub["start"]*1000+offset,end,uncertainty)
    top,prev,done=calibrate(st)
    # GPU query deltas are independent of CPU offset; never clamp them.
    budget=st["error"]+uncertainty+math.ceil(wait["us"]/10)
    if done > end+budget or top < st["submit"]-st["error"] or st["ret"]<st["submit"]:
        raise ValueError("cross-clock event order inconsistent")
    intervals=[(x["start"],x["end"]) for x in records(lines,pids,"slow")
               if x["op"]=="graphics"]
    # Partition just the Map interval, clipping potentially earlier stages.
    edges=[min(end,max(origin,x)) for x in (origin,st["record"],st["submit"],top,prev,done,end)]
    edges=[max(edges[:i+1]) for i in range(len(edges))]
    spans=[(y-x)/1000 for x,y in zip(edges,edges[1:])]
    result=dict(map_us=wait["us"],present_us=present["us"],worker=sub["thread"]!=wait["thread"],
                copy_cpu_us=copy["us"],mode=st["serial"],anchors=n,clock_radius_us=uncertainty/1000,
                calibration_us=st["error"]/1000,record_us=spans[0],batch_us=spans[1],
                pre_submit_us=spans[0]+spans[1],front_us=spans[2],prior_us=spans[3],
                gpu_window_us=spans[4],return_us=spans[5],transfer_us=(done-prev)/1000,
                queue_us=(prev-st["submit"])/1000,submit_call_us=(st["ret"]-st["submit"])/1000,
                graphics_overlap_us=overlap(intervals,origin,min(end,st["submit"]))/1000)
    if abs(sum(spans)-wait["us"])>0.001:
        raise ValueError("duration mismatch")
    history=[e for e in group if e["kind"]>=57]
    if history:
        cs=unique([e for e in history if e["stage"]=="cs-copy" and
                   sub["start"]<=e["start"]<=e["end"]<=wait["end"]],"DXVK copy")
        # Only the library probe (12589) records 65..74. Do not
        # confuse a missing probe with a measured zero-duration event.
        upper=75 if any(e["kind"]>=65 for e in history) else 65
        for stage in vt.STAGES[57:upper]:
            tid=cs["thread"] if stage.startswith(("cs-","vk-")) else wait["thread"]
            result[stage+"_us"]=overlap([(e["start"],e["end"]) for e in history
                                        if e["stage"]==stage and e["thread"]==tid],q,wait["end"])
        if upper == 75:
            result.update(library_waits(history,cs["thread"],q,wait["end"]))
            for kind in ("vs","fs"):
                result["background_"+kind+"_us"]=overlap([
                    (e["start"],e["end"]) for e in history
                    if e["thread"]!=cs["thread"] and e["stage"]=="cs-vk-"+kind],q,wait["end"])
        sync=("map-sync-cs","map-flush","map-wait-gpu")
        result["map-other_us"]=wait["us"]-overlap([
            (e["start"],e["end"]) for e in history
            if e["thread"]==wait["thread"] and e["stage"] in sync],q,wait["end"])
        result["cs_start_us"]=cs["start"]-q
        result["cs_to_record_us"]=(st["record"]-offset-cs["end"]*1000)/1000
        result["history"]=[dict(stage=e["stage"],thread=e["thread"],on_cs=e["thread"]==cs["thread"],
                                start_us=e["start"]-q,end_us=e["end"]-q) for e in history]
    return result


def load(root, tag):
    path=unique(list((root/"results").glob(tag+"-bar?.avt")),"trace")
    with (root/"logs"/(tag+".clock")).open(newline="") as f:
        return analyze(path.read_bytes(),int(path.stem[-1]),csv.DictReader(f),
                       (root/"logs"/(tag+".srv")).read_text(errors="replace").splitlines())


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("root",type=Path)
    cli.add_argument("tag")
    args=cli.parse_args()
    print(json.dumps(load(args.root,args.tag),indent=2))
