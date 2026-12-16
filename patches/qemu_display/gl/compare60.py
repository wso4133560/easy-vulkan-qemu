"""Offline validation of a 60 Hz video in the sampled noVNC desktop.

Frames are matched only by color, without timestamps, monotone filtering
or a preferred neighbor. A color offset common to adjacent references can
make a fixed absolute RMSE gap an unreliable test of ambiguity. Check the
squared-error gap relative to the energy separating the candidate frames
and require agreement from both disjoint checkerboards of the video.
"""
from pathlib import Path
import argparse,csv,json
import numpy as np
import delivery as ev

def errors(ref,obs):
    a=ref.astype('f').reshape(len(ref),-1)
    b=obs.astype('f').reshape(len(obs),-1)
    sq=lambda z: np.einsum("ij,ij->i",z,z,dtype="f8")
    diff=lambda x,y: np.maximum(0,sq(x)[:,None]+sq(y)[None,:]-2.*(x@y.T))/a.shape[1]
    return diff(b,a),diff(a,a)

def measure(ref,root,dest):
    s=ev.read(root/'client/desktop-web.bin')
    a,b=ev.register(s,ref,12,88)
    a,b=a[:,:-14],b[:,:-14]
    assert s['w'][0]==1024 and s['h'][0]==768
    mask=np.indices(a.shape[1:3]).sum(axis=0)%2==0
    e0,r0=errors(a[:,mask],b[:,mask])
    e1,r1=errors(a[:,~mask],b[:,~mask])
    e=(e0+e1)*0.5
    r=(r0+r1)*0.5
    n=np.arange(len(s))
    best=np.argmin(e,axis=1)
    rms=np.sqrt(e[n,best])
    twin=(e0.argmin(axis=1)==best)&(e1.argmin(axis=1)==best)
    # Zero means equally close. A perfect observation gives a ratio of one.
    # Compare EVERY rival to the winner, not only its nearest neighbor.
    ratio=(e-e[n,best,None])/np.maximum(r[best],1e-5)
    ratio[n,best]=np.inf
    gap=ratio.min(axis=1)
    keep=(rms<=22)&twin&(gap>=0.40)
    selected=np.where(keep,best,-1)
    raw=list(csv.DictReader((root/'canvas.csv').open()))
    strict=np.array([int(i['frame'])for i in raw])
    assert (strict[strict>=0]==best[strict>=0]).all()
    original=json.loads((root/'content.json').read_bytes())['canvas']
    valid=np.flatnonzero(selected>=0)
    groups=np.split(valid,np.flatnonzero(np.diff(s['sample'][valid])>900000)+1)
    assert len(groups)==len(original)==2
    audits=[]
    for g,old in zip(groups,original):
        span=slice(g[0],g[-1]+1)
        assert s['seq'][g[0]]<=old['seq_start'] and s['seq'][g[-1]]>=old['seq_end']
        audit=ev.transitions(s[span],selected[span],0,359)
        holds=audit.pop('holds')
        audit.update(seq_start=int(s['seq'][g[0]]),seq_end=int(s['seq'][g[-1]]),
            first=int(selected[g[0]]),last=int(selected[g[-1]]),
            start=int(s['sample'][g[0]]),end=int(s['sample'][g[-1]]),
            min_confidence=round(float(gap[span].min()),4),
            max_error=round(float(rms[span].max()),4),
            strict_unique=old['unique'],strict_unknown=old['unknown'],
            disagreement=int((~twin[span]).sum()),
            max_hold=max((du for a,b,du in holds),default=None),
            coalesced_draws=int(np.maximum(np.diff(s["detail"][span].astype("i8"))-1,0).sum()))
        print(root.name,old['unique'],'->',audit['unique'],'unknown',audit['unknown'],'disagree',audit['disagreement'],'min',audit['min_confidence'],'rev',audit['reversed'][:4])
        audits.append(audit)
    dest.mkdir(parents=True,exist_ok=True)
    ev.save(dest/'canvas.csv',(dict(row,frame=int(v),old=row['frame'],part0=int(p),part1=int(q),
               confidence=round(float(h),5)) for row,v,p,q,h in zip(raw,selected,e0.argmin(1),e1.argmin(1),gap)))
    (dest/'content.json').write_text(json.dumps(dict(canvas=audits),indent=2)+'\n')

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('folder',type=Path)
    p.add_argument('names',nargs='*')
    args=p.parse_args()
    base=args.folder
    ref=np.memmap(base/'ref709.bgra','u1','r').reshape(360,540,960,4)[:,:,:,2::-1]
    for path in sorted((base/'raw').glob('*/valid')):
        run=path.parent
        if args.names and run.name not in args.names:continue
        if not (run/'canvas.csv').is_file():continue
        dest=base/'audit'/run.name
        if (dest/'content.json').exists():continue
        measure(ref,run,dest)

