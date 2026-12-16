"""Join trace markers to observed frame content by PTS. Producer timings stay separate.

Only accepts a known constant-rate source with frame 0 at media time zero.
Never assign a window buffer to a media PTS on the basis of time proximity.
"""
import argparse
from pathlib import Path
import csv
import json
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import edge_first_frame as edge
import venus_timeline
import window_producer
import window_timing
from delivery import save
from evidence import metrics


def media_map(events,origin,period,size):
    lookup={}
    for r in events:
        pts=r.get("pts")
        if pts is None or pts%period or not 0<=pts//period<size:
            raise ValueError("missing or unexpected media timestamp")
        lookup.setdefault(pts//period,r['ts']-origin)
    return lookup


def submitted(events):
    requests=[e for e in events if e['name']==edge.SUBMIT]
    result=[]
    for sink in (e for e in events if e['name']==edge.SINK):
        parent=[r for r in requests if edge.nested(r,sink)]
        if len(parent)>1:
            raise ValueError("ambiguous submit call")
        if parent:
            result.append(dict(parent[0],ts=sink['ts']))
    return result


def analyze(d,trace,period,etw):
    data=json.loads((d/'page.json').read_text())
    raw=json.loads(trace.read_bytes())['traceEvents']
    events=edge.extract(raw)
    plays=edge.analyze(events,data)
    driver,=d.glob("*.avt")
    rows=window_producer.collect(venus_timeline.events(driver.read_bytes()))
    if etw:
        window_producer.join(rows,window_timing.read_etw(etw))
    save(d/"producer.csv",rows)
    with (d/'anchors.csv').open() as f:
        anchors=list(csv.DictReader(f))
    if [q["key"] for q in anchors]!=["a","b"]:
        raise ValueError("missing guest anchors")
    offsets=[int(q['delta_us'])for q in anchors]
    origin=min(offsets)
    with (d/"timeline.csv").open() as f:
        timeline=list(csv.DictReader(f))
    out=[]
    report=[]
    gpu=[]
    for m,r in zip(plays,data['runs']):
        i=r["index"]
        start=m["start_us"]
        end,=[q["ts"] for q in events if q['name']==f'hold52-{i}-ended']
        if not int(anchors[0]['guest_us'])<start<end<int(anchors[1]['guest_us']):
            raise ValueError("guest interval outside anchors")
        active=[q for q in events if q["pid"]==m["pid"] and start<=q["ts"]<end]
        def index(items):
            return media_map(items,start,period,r['total'])
        lookups={k:index(q for q in active if q['name']==name)
                 for k,name in [('decoded',edge.DECODE),('selected',edge.SELECT)]}
        lookups["sink"]=index(submitted(active))
        pts={round(f[1]*1000000/period) for f in r['frames']}
        src=[q for q in timeline if int(q['play'])==i]
        if [int(q['frame']) for q in src]!=list(range(r['total'])):
            raise ValueError("inconsistent sample and trace")
        for q in src:
            frame=int(q['frame'])
            sample={k:int(v)-start-origin if v else None for k,v in q.items() if k.endswith("_us")}
            if any(t is not None and not -50000<t<end-start+500000 for t in sample.values()):
                raise ValueError("clock disagreement")
            out.append(dict(play=i,frame=frame,pts_us=frame*period,rvfc=int(frame in pts),
                            **{k+"_us":v.get(frame)for k,v in lookups.items()},**sample))
        present=[]
        for q in raw:
            if q.get("ph")!="X" or q["name"] not in (
                "DCompPresenter::Present","DCLayerTree::CommitAndClearPendingOverlays",
                "SwapChainPresenter::ReallocateSwapChain","DXGISwapChainImageBacking::Present",
                "SkiaOutputSurfaceImplOnGpu::SwapBuffers","RasterDecoderImpl::DoReadbackARGBImagePixelsINTERNAL",
                "RasterImplementation::ReadbackImagePixels","ImplementationBase::WaitForCmd"
            ) or not start<=q['ts']<end:
                continue
            gpu.append(dict(play=i,pid=q['pid'],tid=q['tid'],name=q['name'],
                            at_us=q['ts']-start,duration_us=q['dur']))
            if q["name"]=="DCompPresenter::Present":
                present.append((q["ts"]-start,q['dur']))
        selected=[q for q in rows if start<=q["begin"]<end]
        update=[q['update']-q['complete']for q in selected if q.get('update')]
        report.append(dict(index=i,start_qpc_us=start,anchor_delta_us=origin,
            anchor_spread_us=max(offsets)-origin,first_frame=m,
            missing={k:sorted(set(range(r["total"]))-v.keys())for k,v in lookups.items()},
            gpu_wait_us=metrics([q['wait_us'] for q in selected]),
            producer_count=len(selected),dwm_update_after_complete_us=metrics(update),
            present_first_second=sorted((q for q in present if q[0]<1000000),key=lambda q:-q[1])[:4]))
    save(d/"observed.csv",out)
    if gpu:
        save(d/"composition.csv",sorted(gpu,key=lambda q:(q["play"],q["at_us"])))
    (d/"trace.json").write_text(json.dumps(report,indent=2)+"\n")
    return report


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("run",type=Path)
    p.add_argument("trace",type=Path)
    p.add_argument("--period",type=int,default=40000,help="media frame duration in microseconds")
    p.add_argument("--etw",type=Path)
    a=p.parse_args()
    if a.period<1:
        p.error("positive period required")
    for r in analyze(a.run,a.trace,a.period,a.etw):
        print(r["index"],r["missing"],r["gpu_wait_us"],r["present_first_second"][:1])

