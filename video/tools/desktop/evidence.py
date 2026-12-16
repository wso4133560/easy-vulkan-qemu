"""Summarize observed image identities, never inferring a display from an API return."""
import argparse
import csv
import json
from pathlib import Path
import numpy as np
from delivery import read, save


def metrics(us):
    if not len(us):
        return None
    v=np.asarray(us,dtype='i8')
    return dict(n=len(v),p50=int(np.median(v)),p95=int(np.percentile(v,95)),
                max=int(v.max()),min=int(v.min()))


def validate_pair(a,b):
    """Only pair ordered transfers when all recorded RGB samples agree."""
    if len(a)!=len(b):
        return dict(paired=False,reason="stream lengths differ")
    if not np.array_equal(a["rgb"],b["rgb"]):
        return dict(paired=False,reason="RGB sample mismatch")
    latency=b["sample"].astype("i8")-a["sample"].astype("i8")
    if np.any(latency<0):
        return dict(paired=False,reason="ambiguous stream alignment")
    return dict(paired=True,transfer_to_egl_us=metrics(latency))


def first(rows,group):
    return {r["frame"]:r["sample_us"] for r in reversed(rows)
            if group["start"]<=r["sample_us"]<=group["end"] and r["frame"]>=0}


def read_ids(path):
    with path.open() as f:
        return [{k:int(r[k]) for k in ("seq","sample_us","frame","begin_us","end_us","detail")}
                for r in csv.DictReader(f)]


def ordered_jobs(server,canvas):
    """Only compare ordered jobs during a known interval, with no unseen draws."""
    a=[q["frame"] for q in server]
    b=[q["frame"] for q in canvas]
    if (not a or a!=b or -1 in a or
            any(y["detail"]!=x["detail"]+1 for x,y in zip(canvas,canvas[1:]))):
        return dict(ordered=False)
    latency=[y["begin_us"]-x["sample_us"] for x,y in zip(server,canvas)]
    if min(latency)<0:
        return dict(ordered=False)
    return dict(ordered=True,jobs=len(a),job_to_draw_us=metrics(latency))



def inspect(d):
    content=json.loads((d/"content.json").read_text())
    ids={k:read_ids(d/(k+".csv")) for k in content}
    a,b=read(d/"in.bin"),read(d/"out.bin")
    summary=validate_pair(a,b)
    summary["sample_us"]={k:metrics([r["end_us"]-r["sample_us"] for r in rws])
                          for k,rws in ids.items()}
    summary["plays"]=[]
    timeline=[]
    for play,base in enumerate(content["input"]):
        layers={k:first(rws,content[k][play]) for k,rws in ids.items()}
        entry=dict()
        observed={}
        for name,rws in ids.items():
            group=content[name][play]
            rows=[r for r in rws if group["start"]<=r["sample_us"]<=group["end"]]
            observed[name]=rows
            if not rows or len(layers[name])!=group["unique"]:
                raise ValueError("time window or matched content inconsistent")
            data={k:group[k] for k in ("unique","unknown","reversed","max_hold","long","missing")}
            data["updates"]=len(rows)
            data["step_us"]=metrics(np.diff([r["sample_us"] for r in rows]))
            if name=="canvas":
                data["coalesced_draws"]=group.get("coalesced_draws")
                data["draw_to_raf_us"]=metrics([r["sample_us"]-r["begin_us"] for r in rows])
            upstream={"output":"input","server":"output",
                      "canvas":"server" if "server" in layers else "output"}.get(name)
            if upstream:
                parent=layers[upstream]
                now=layers[name]
                data["upstream"]=upstream
                data["absent_downstream"]=sorted(parent.keys()-now.keys())
                data["absent_upstream"]=sorted(now.keys()-parent.keys())
                # First observation of the same content. Not a latency estimate
                # for reordered or unobserved frames, nor a photon timestamp.
                if not group["reversed"] and not content[upstream][play]["reversed"]:
                    data["first_delta_us"]=metrics([now[i]-parent[i] for i in now.keys()&parent.keys()])
            entry[name]=data
        if "server" in observed and "canvas" in observed:
            entry["canvas"]["server_comparison"]=ordered_jobs(observed["server"],observed["canvas"])
        summary["plays"].append(entry)
        for frame in sorted(set(layers["input"])|set(base["missing"])):
            timeline.append(dict(play=play+1,frame=frame,**{k+"_us":v.get(frame) for k,v in layers.items()}))
    save(d/"timeline.csv",timeline)
    (d/"audit.json").write_text(json.dumps(summary,indent=2)+"\n")
    return summary


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run",type=Path,nargs="+")
    for directory in parser.parse_args().run:
        s=inspect(directory)
        print(directory.name,s.get("transfer_to_egl_us",s.get("reason")),
              [[(k,e["unique"]) for k,e in play.items()] for play in s["plays"]])

