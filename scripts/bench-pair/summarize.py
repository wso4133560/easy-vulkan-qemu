"""Validate a matched vkQuake capture and compute empirical nearest-rank P95 and P99."""
import json
import math
import re
import statistics
import sys
from pathlib import Path

def percentile(values, fraction):
    return sorted(values)[math.ceil(len(values) * fraction) - 1]

def read_run(root, path):
    number, width, backend = re.fullmatch(r"r(\d+)-(\d+)-(easy|venus)",path.stem).groups()
    width = int(width)
    height = {640:480,1920:1080}[width]
    text = path.read_text(errors="replace")
    if f"PAIR DONE {path.stem}" not in text or "PAIR ERROR" in text:
        raise ValueError(f"{path}: incomplete game")
    if "NVIDIA GeForce RTX 3080" not in text:
        raise ValueError(f"{path}: wrong adapter")
    match = re.search(r"^GAME (969) frames\s+([\d.]+) seconds\s+([\d.]+) fps",text,re.M)
    _, seconds, fps = match.groups()
    capture = re.search(r"^FRAME extent=(\d+)x(\d+) mode=(\d+) hz=(\d+) recreated=0 failed=0$",text,re.M)
    actual_width, actual_height, mode, hz = map(int, capture.groups())
    if (actual_width,actual_height)!=(width,height):
        raise ValueError(f"{path}: mismatched swapchain")
    ticks = list(map(int,re.search(r"^TICKS (.+)$",text,re.M)[1].split()))
    if len(ticks)!=800 or min(ticks)<=0:
        raise ValueError(f"{path}: invalid frame window")
    if "Monitor is On" not in (root/f"{path.stem}.display").read_text():
        raise ValueError(f"{path}: display state")
    result = dict(round=int(number),width=width,height=height,backend=backend,game_frames=969,seconds=float(seconds),fps=float(fps),present_mode=mode)
    if backend=="easy":
        render=(root/f"{path.stem}.renderer").read_text()
        draws=int(re.search(r"draws=(\d+) dispatches=",render)[1])
        if draws<=0: raise ValueError(f"{path}: zero draws")
        result["renderer_draws"]=draws
    intervals=[v*1000/hz for v in ticks]
    result.update(p95_ms=percentile(intervals,.95),p99_ms=percentile(intervals,.99),intervals=len(intervals))
    return result,intervals

def main():
    root=Path(sys.argv[1]) if len(sys.argv)>1 else Path.cwd()
    groups={}
    runs=[]
    for path in sorted(root.glob("r*-*-*.guest")):
        run, intervals=read_run(root,path)
        runs.append(run)
        groups.setdefault((run["width"],run["backend"]),[]).append((run,intervals))
    if len(groups)!=4: raise ValueError("four cells required")
    cells=[]
    for (width,backend),group in sorted(groups.items()):
        if {run["round"] for run,_ in group}!={1,2,3} or len(group)!=3:
            raise ValueError(f"{width} {backend}: three independent rounds required")
        pooled=[v for _,intervals in group for v in intervals]
        fps=[run["fps"] for run,_ in group]
        cells.append(dict(width=width,backend=backend,fps=fps,median_fps=statistics.median(fps),
                          pooled_intervals=len(pooled),p95_ms=percentile(pooled,.95),p99_ms=percentile(pooled,.99)))
    print(json.dumps(dict(runs=runs,cells=cells),indent=2))

if __name__=="__main__":
    main()
