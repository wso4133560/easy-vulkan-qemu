"""Match shared DDI events to bounded composition epochs on the guest QPC."""
from pathlib import Path
from collections import defaultdict
import csv
import sys

import onset_clock
import present_clock
import window_chain as chain


def first_draw(rows):
    return min((e for e in rows if (e["width"],e["height"])==(960,540)
                and e["read"] is not None), key=lambda x:x["read"], default=None)


def single(events, pid, tid, start, stop):
    matches=[e for e in events if e["pid"]==pid and e["tid"]==tid
             and start <= e["ms"] <= stop]
    return matches[0] if len(matches)==1 else None


def enclosing(events, begin, end, tid, point):
    """An incomplete or repeated begin on the same thread cannot prove a span."""
    key=None
    ambiguous=False
    for e in events:
        if e["tid"]!=tid:
            continue
        if e["id"]==begin:
            if key is not None:
                ambiguous=True
            key=e["ms"]
        elif e["id"]==end:
            if key is not None and not ambiguous and key <= point <= e["ms"]:
                return (key,e["ms"])
            key=None
            ambiguous=False
    return None


def portion(start, stop, span):
    if not span:
        return None
    return max(0.,min(stop,span[1])-max(start,span[0]))

def matching_token(events, submit, dxgi):
    if not dxgi:
        return None
    a,b=dxgi
    def eligible(r):
        return (r["id"]==201 and r["provider"]=="update" and r["key"] and
                r["surface"] and r["width"] in (0,960) and r["height"] in (0,540))
    return single([e for e in events if eligible(e)],submit["pid"],submit["tid"],a,b)


def transitions(events, token):
    if not token:
        return []
    return [e for e in events if e["provider"]=="update" and e["id"]==301
            and e["key"]==token["key"] and e["surface"]==token["surface"]
            and e["count"]==token["count"] and e["ms"]>=token["ms"]]


def read_rows(path):
    def cast(value):
        if not value:
            return None
        try:
            return int(value)
        except ValueError:
            try:
                return float(value)
            except ValueError:
                return value
    with path.open(newline="") as f:
        return [{k:cast(v) for k,v in x.items()} for x in csv.DictReader(f)]


def analyze_one(key,play,rows,events,resources,primary,dwm):
    used=first_draw(rows)
    if not used:
        raise ValueError("missing video draw")
    def own(kind):
        return [u for u in resources if u["key"]==used["key"] and u["kind"]==kind]
    callback,=[r for r in own(3) if r["pid"]==used["pid"] and r["b"]==used["submit"]]
    opened,=[r for r in own(2) if r["pid"]==dwm and r["a"]==used["open_start"]]
    start,stop=callback["b"],opened["a"]
    if stop<start:
        raise ValueError("no positive submit-open window for this resource")
    def delta(t):
        return None if t is None else t-start
    def first(group):
        return min((r["ms"]for r in group),default=None)
    compositor=[r for r in events if r["provider"]=="dwm" and r["pid"]==dwm]
    dxgi=[r for r in events if r["provider"]=="dxgi" and r["pid"]==callback["pid"]]
    spans=[enclosing(dxgi,i,i+1,callback["tid"],start) for i in (42,55)]
    actual=[p for p in spans if p and p[0]<=callback["a"]]
    dx=actual[0] if len(actual)==1 else None
    thread=opened["tid"]
    token=matching_token(events,callback,dx)
    changes=transitions(events,token)
    # The DWM 196 value matches the composition surface LUID on this build,
    # not a unique presentation. Never use it as a per-buffer frame ID.
    frame=enclosing(compositor,10,12,thread,stop)
    updates=[e for e in compositor if frame and token and e["id"]==196
             and e["key"]==token["surface"] and e["tid"]==thread
             and max(stop,frame[0])<=e["ms"]<=frame[1]]
    commits=[r for r in events if r["provider"]=="commit" and r["id"]==25
             and r["pid"]==callback["pid"] and r["tid"]==callback["tid"] and start<=r["ms"]<stop]
    batches=[r for r in compositor if r["id"]==323 and r["producer"]==callback["pid"]
              and start<=r["ms"]<=used["read"]]
    tag=callback["key"]
    out=dict(id=key,play=play,tag=tag,seq=used["seq"],edge_pid=callback["pid"],
             edge_tid=callback["tid"],open_tid=thread,submit=start,open_start=stop,
             gap=stop-start,dxgi_tail=delta(dx[1])if dx else None,
             open_duration=used["open"]-stop,open_to_draw=used["read"]-used["open"],
             first_draw=delta(used["read"]),
             next_primary=delta(min(p["entry"] for p in primary if p["entry"]>=used["read"])),
             token=delta(token["ms"]) if token else None,
             state_count=len(changes),surface_in_frame=delta(first(updates)) if len(updates)==1 else None,
             commit_count=len(commits),commit_first=delta(first(commits)),
             batch_count=len(batches),batch_first=delta(first(batches)),
             history_inside=sum(start<r["ms"]<stop and r["id"]==64 for r in compositor),
             schedule_inside=sum(start<r["ms"]<stop and r["id"]==15 for r in compositor))
    for a,b,field in [(10,12,"frame"),(13,14,"render"),(59,60,"direct"),
                      (63,65,"history"),(194,195,"surface"),(157,158,"update")]:
        span=enclosing(compositor,a,b,thread,stop)
        out[field+"_start"]=delta(span[0]) if span else None
        out[field+"_end"]=delta(span[1]) if span else None
    for a,b,field in [(6,7,"vblank"),(8,9,"work")]:
        holds=[]
        for rec in compositor:
            if rec["id"]!=a or rec["tid"]!=thread:
                continue
            span=enclosing(compositor,a,b,thread,rec["ms"])
            if span:
                holds.append(portion(start,stop,span))
        out[field+"_in_gap"]=sum(holds) if holds else None
    # Same producer thread is weaker evidence than a shared submit tag.
    c=first(commits)
    out["commit_to_frame"]=frame[0]-c if frame and c is not None else None
    out["frame_to_open"]=stop-frame[0] if frame else None
    out["token_to_last_state"]=changes[-1]["ms"]-start if changes else None
    out["token_width"]=token["width"] if token else None
    out["token_height"]=token["height"] if token else None
    out["main_in_producer_gap"]=sum(portion(start,c,(x["create"],x["complete"]))
           for x in rows if x["tid"]==callback["tid"] and x["pid"]==callback["pid"]
           and (x["width"],x["height"])==(1024,736)) if c is not None else None
    return out


def analyze(base, clocks, linked, dest, keys):
    import json
    from bisect import bisect_left
    dest.mkdir(parents=True,exist_ok=True)
    reference=present_clock.load_events(base/"meta/presents.csv")[0]
    hz,dwm=reference["hz"],reference["pid"]
    headers=sorted(read_rows(base/"meta/handoff.csv"),key=lambda r:r["qpc"])
    stamps=[r["qpc"]for r in headers]
    def indexed(path):
        data=defaultdict(list)
        for r in read_rows(path):
            data[r["id"],r["play"]].append(r)
        return data
    created=indexed(linked/"resources.csv")
    events=indexed(linked/"events.csv")
    primary=indexed(clocks/"present.csv")
    cuts=[]
    evidence=[]
    for key in keys:
        p=base/"raw"/key
        page=json.loads((p/"page.json").read_bytes())
        ids=onset_clock.edge_processes(next(p.glob("*.com")).read_text(errors="ignore"),key)
        offset,_=onset_clock.page_offset(page["anchors"])
        for j,play in enumerate(page["runs"],1):
            origin=offset+1000*play["playMs"]
            left,right=[bisect_left(stamps,(origin+t)*hz/1e6)for t in (-100000,1100000)]
            sub=[]
            k=int(key),j
            for row in headers[left:right]:
                if row["pid"] not in ids|{dwm} and row["provider"]!="update":
                    continue
                ms=(row["qpc"]*1e6/hz-origin)/1000
                sub.append(dict(row,ms=ms))
            result=analyze_one(int(key),j,created[k],sub,events[k],primary[k],dwm)
            cuts.append(result)
            for e in sub:
                delta=e["ms"]-result["submit"]
                if -60<=delta<=result["gap"]+30:
                    evidence.append(dict(run=int(key),play=j,delta=delta,**e))
    chain.write(dest/"intervals.csv",cuts)
    chain.write(dest/"windows.csv",evidence)
    print("guest intervals",len(cuts),"events",len(evidence))


if __name__=="__main__":
    analyze(*map(Path,sys.argv[1:5]),sys.argv[5:])
