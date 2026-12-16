"""Compare content at desktop handoffs with independent clocks and frame identities.

Records are produced by observe.h and canvas.html. Counts describe updates at
each observation point, not refreshes of a physical panel. Requires numpy.
"""
from pathlib import Path
import csv
import numpy as np

SAMPLE = np.dtype([("begin","<u8"),("sample","<u8"),("end","<u8"),
                   ("w","<u4"),("h","<u4"),("seq","<u4"),("detail","<u4"),
                   ("rgb","u1",(96,128,3))])
assert SAMPLE.itemsize == 36904


def read(path):
    path = Path(path)
    n, remainder = divmod(path.stat().st_size, SAMPLE.itemsize)
    if not n or remainder:
        raise ValueError("empty or truncated sample stream")
    s = np.memmap(path, dtype=SAMPLE, mode="r")
    if (np.any(s["begin"] > s["sample"]) or np.any(s["sample"] > s["end"])
            or np.any(np.diff(s["sample"].astype("i8")) < 0)
            or np.any(np.diff(s["seq"].astype("i8")) != 1)
            or not s["seq"][0]):
        raise ValueError("clock reversal or observer sequence gap")
    if (np.min(s["w"]) < 128 or np.min(s["h"]) < 96 or
            np.any(s["w"] != s["w"][0]) or np.any(s["h"] != s["h"][0])):
        raise ValueError("split the stream at resize or invalid surface")
    return s


def save(path, rows):
    rows = list(rows)
    if not rows:
        raise ValueError("no observations")
    with Path(path).open("w", newline="", encoding="utf8") as f:
        w = csv.DictWriter(f, list(rows[0]))
        w.writeheader()
        w.writerows(rows)


def numbered(s):
    """Each block and its inverse must agree. White/black guards reject idle frames."""
    width, height = int(s["w"][0]), int(s["h"][0])
    xs = np.floor((np.arange(20)*32 + 16 + (width-640)//2)*128/width).astype(int)
    if width < 640 or height < 360 or len(set(xs)) != 20:
        raise ValueError("invalid marker dimensions")
    # Read three scanlines independently to catch partial updates.
    ys = np.array([48-9600//height,48,48+9600//height])
    colors = s["rgb"][:,ys[:,None],xs,:].astype("i2")
    bright = np.all(colors >= 170,axis=-1)
    dark = np.all(colors <= 75,axis=-1)
    valid = (np.all(bright|dark,axis=(1,2)) &
             np.all(bright[:,:,0] & dark[:,:,1] & dark[:,:,18] & bright[:,:,19],axis=1) &
             np.all(bright[:,:,2:10] == dark[:,:,10:18],axis=(1,2)) &
             np.all(bright == bright[:,1:2,:],axis=(1,2)))
    values = (bright[:,1,2:10] @ (1 << np.arange(8))).astype(int)
    return np.where(valid,values,-1)


def register(s, ref, left, top):
    """Register a fixed video rectangle. Corners are in desktop pixels."""
    width, height = int(s["w"][0]), int(s["h"][0])
    rh, rw = ref.shape[1:3]
    x = (2*np.arange(128)+1)*width//256 - left
    y = (2*np.arange(96)+1)*height//192 - top
    ix, = np.where((x >= 8) & (x < rw-8))
    iy, = np.where((y >= 8) & (y < rh-8))
    if ix.size*iy.size < 600 or x.min() > 8 or y.min() > 8 or x.max() < rw-9 or y.max() < rh-9:
        raise ValueError("incomplete or too small video rectangle")
    return (ref[:,y[iy,None],x[ix],:],s["rgb"][:,iy[:,None],ix,:])


def match(ref, observed, max_rmse, min_gap, chunk=64):
    """Find nearest and runner-up by RGB error without a temporal prior.

    Similar references and uncertain matches stay unknown. No interpolation.
    """
    if (ref.ndim != 4 or ref.shape[0] < 2 or ref.shape[1:] != observed.shape[1:]
            or len(observed)==0 or chunk <= 0 or max_rmse <= 0 or min_gap <= 0):
        raise ValueError("invalid inputs to content matching")
    a = ref.astype("f").reshape(len(ref),-1)
    size = a.shape[1]
    norm = np.einsum("ij,ij->i",a,a,dtype="f8")
    scores=[]
    for i in range(0,len(observed),chunk):
        b = observed[i:i+chunk].astype("f").reshape(-1,size)
        bnorm = np.einsum("ij,ij->i",b,b,dtype="f8")
        # Score every reference, including adjacent and near-duplicate frames.
        d = bnorm[:,None]+norm[None,:]-2*(b @ a.T)
        scores.append(np.sqrt(np.maximum(d,0)/size))
    score=np.vstack(scores)
    best=np.argmin(score,axis=1)
    first,second=np.partition(score,1,axis=1)[:,:2].T
    good=(first <= max_rmse) & (second-first >= min_gap)
    return np.where(good,best,-1), first, second-first


def transitions(s, ids, low, high):
    """Summarize an externally delimited playback. Unknown observations break proof."""
    if low > high or len(s) != len(ids) or not len(ids):
        raise ValueError("empty or invalid playback")
    t = s["sample"].astype("i8")
    seen = set()
    last = None
    skipped, reversed_at, uncertain, holds = [], [], [], []
    for i, value in enumerate(ids):
        n = int(value)
        if n == -1:
            uncertain.append(i)
            last = None
            continue
        if not low <= n <= high:
            raise ValueError("outside expected range")
        seen.add(n)
        if last is not None:
            j,prev = last
            if prev == n:
                continue
            if n > prev+1:
                skipped.extend(range(prev+1,n))
            if n < prev:
                reversed_at.append((prev,n))
            holds.append((prev,n,int(t[i]-t[j])))
        last=(i,n)
    return dict(unique=len(seen), missing=sorted(set(range(low,high+1))-seen),
                skipped=skipped,reversed=reversed_at,unknown=len(uncertain),
                holds=holds)

