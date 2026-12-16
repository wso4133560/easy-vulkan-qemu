"""Audit desktop delivery without forcing a monotonic frame match."""
from argparse import ArgumentParser
from pathlib import Path
import csv,json
import numpy as np
import delivery as ev

def levels(d,canvas_only):
    host=[("input",d/"in.bin"),("output",d/"out.bin")]
    client=("canvas",d/"client/desktop-web.bin")
    if canvas_only:
        if not client[1].is_file() or any((d/f).exists() for f in ("in.bin","out.bin","vnc.bin")):
            raise ValueError("expected only client capture without host probes")
        return [client]
    if (d/"vnc.bin").is_file():
        host.append(("server",d/"vnc.bin"))
    if (d/"client").exists():
        host.append(client)
    return host


def main():
    p=ArgumentParser(description=__doc__)
    p.add_argument("run",type=Path)
    p.add_argument("--canvas-only",action="store_true",
                   help="require only noVNC samples from an uninstrumented host")
    p.add_argument("--ref",type=Path)
    p.add_argument("--rect",type=int,nargs=4,metavar=("X","Y","WIDTH","HEIGHT"))
    p.add_argument("--canvas-shift",type=int,nargs=2,metavar=("DX","DY"),default=(0,0),
                   help="calibrated source origin offset for canvas pixel centres")
    p.add_argument("--trim-bottom",type=int,default=0,metavar="ROWS",
                   help="ignore this many sampled rows of player controls")
    p.add_argument("--max-error",type=float,default=22.)
    p.add_argument("--min-gap",type=float,default=3.)
    p.add_argument("--plays",type=int,choices=(1,2),default=1)
    p.add_argument("--output",type=Path)
    args=p.parse_args()
    if bool(args.rect)!=bool(args.ref):
        p.error("--rect and --ref go together")
    if args.trim_bottom<0 or (not args.ref and (any(args.canvas_shift) or args.trim_bottom)):
        p.error("image calibration requires a reference and a nonnegative row count")
    if args.ref:
        x,y,w,h=args.rect
        ref=np.memmap(args.ref,"u1","r").reshape(-1,h,w,4)[:,:,:,2::-1]
    d=args.run
    result=args.output or d
    result.mkdir(exist_ok=True,parents=True)
    report={}
    for layer,path in levels(d,args.canvas_only):
        s=ev.read(path)
        if layer=="canvas" and np.any(np.diff(s["detail"].astype("i8"))<0):
            raise ValueError("canvas draw count reversed")
        if args.ref:
            dx,dy=args.canvas_shift if layer=="canvas" else (0,0)
            a,b=ev.register(s,ref,x+dx,y+dy)
            if args.trim_bottom:
                a,b=a[:,:-args.trim_bottom],b[:,:-args.trim_bottom]
                if a.shape[1]*a.shape[2]<600:
                    raise ValueError("not enough visible content after cropping")
            ids,err,margin=ev.match(a,b,args.max_error,args.min_gap)
            low,high=0,len(ref)-1
        else:
            ids=ev.numbered(s)
            err=margin=np.zeros(len(s))
            low,high=1,150
        ev.save(result/(layer+".csv"),(dict(seq=int(r["seq"]),begin_us=int(r["begin"]),
            sample_us=int(r["sample"]),end_us=int(r["end"]),detail=int(r["detail"]),
            frame=int(i),error=round(float(a),3),margin=round(float(b),3)) for r,i,a,b in zip(s,ids,err,margin)))
        good=np.flatnonzero(ids>=0)
        if not len(good):raise ValueError("no recognized frames in "+layer)
        # Separate two independent playbacks by the known idle interval.
        breaks=np.flatnonzero(np.diff(s["sample"][good])>900000)+1
        groups=np.split(good,breaks)
        if len(groups)!=args.plays:
            raise ValueError(f"{layer}: unexpected playback windows {[len(g) for g in groups]}")
        report[layer]=[]
        for index,g in enumerate(groups):
            span=slice(g[0],g[-1]+1)
            audit=ev.transitions(s[span],ids[span],low,high)
            holds=audit.pop("holds")
            audit.update(first=int(ids[g[0]]),last=int(ids[g[-1]]),
                         start=int(s['sample'][g[0]]),end=int(s['sample'][g[-1]]),
                         seq_start=int(s['seq'][g[0]]),seq_end=int(s['seq'][g[-1]]),
                         max_hold=max((du for a,b,du in holds),default=None),
                         long=[h for h in holds if h[2]>=80000])
            if layer=="canvas":
                audit["coalesced_draws"]=int(np.maximum(np.diff(s["detail"][span].astype("i8"))-1,0).sum())
            report[layer].append(audit)
            print(layer,index+1,len(g),audit["unique"],"missing",audit["missing"][:16],
                  "unknown",audit["unknown"],"reverse",audit["reversed"][:5],"peak",audit["max_hold"])
    (result/"content.json").write_text(json.dumps(report,indent=2)+"\n")

if __name__=="__main__":
    main()

