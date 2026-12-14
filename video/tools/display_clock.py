"""Offline Edge/Viz + DWM + Triton analysis. All times are guest QPC microseconds.

DWM samples aren't hardware interrupts. Pair BeginFrame and video deadlines
exactly, and swaps by ID. Only report time proximity across unrelated layers.
"""
import argparse
from bisect import bisect_right
from collections import defaultdict
import csv
import json
from math import ceil
from pathlib import Path


def vblanks(rows):
    out = []
    for r in rows:
        if int(r['hresult'], 0) != 0 or not int(r['vblank_qpc']):
            continue
        t = int(r['vblank_qpc']) * 1000000 // int(r['qpc_frequency'])
        if out and t < out[-1]:
            raise ValueError('non-monotonic DWM clock')
        if not out or t != out[-1]:
            out.append(t)
    return out


def align(ticks, deadlines):
    by_deadline = defaultdict(list)
    for tick in ticks:
        by_deadline[tick[2]].append(tick)
    return [by_deadline[d][0] for d in deadlines if len(by_deadline[d]) == 1]


def stats(us):
    values = sorted(us)
    return dict(n=len(values), p50=values[(len(values)-1)//2],
                p95=values[ceil(.95*len(values))-1], max=values[-1]) if values else dict(n=0)


def gaps(ts):
    return stats([b-a for a,b in zip(ts,ts[1:])])


def analyze(events, clock, driver, out):
    events = sorted(events, key=lambda e: e['ts'])
    play, = [e['ts'] for e in events if e['name']=='hold52-1-play']
    gpu, = {e['pid'] for e in events if e['name']=='SendBeginFrameDecision'}
    lo, hi = play+6000000, play+30000000
    blank = vblanks(clock)
    if not blank or blank[0] >= lo or blank[-1] < hi:
        raise ValueError('DWM coverage')
    ticks, updates, swaps = [], [], defaultdict(dict)
    for e in events:
        a = e.get('args', {})
        t = e['ts']
        if e['name']=='VideoFrameCompositor::UpdateCurrentFrame':
            updates.append((t,a['deadline_min']))
        if e['pid'] != gpu:
            continue
        if e['name']=='ExternalBeginFrameSource::OnBeginFrame':
            b = a['begin_frame_args']
            ft = b['frame_time_us']
            ticks.append((t,ft,ft+b['interval_delta_us']))
        if e['name']=='Graphics.Pipeline':
            s = a.get('chrome_graphics_pipeline', {})
            if 'display_trace_id' in s:
                swaps[s['display_trace_id']][s.get('step')] = t
    if not updates or updates[-1][0]<hi:
        raise ValueError('video coverage')
    deadlines = [d for t,d in updates if lo<=t<hi]
    subset = [x for x in ticks if lo<=x[0]<hi]
    exact = align(ticks, deadlines)
    if not subset or not exact:
        raise ValueError('no matching clocks')
    post, ack, overlap = [], [], []
    presents = [(int(x['start']),int(x['end'])) for x in driver
                if int(x['pid'])==gpu and x['stage']=='present']
    if not any(lo <= a < hi for a,b in presents):
        raise ValueError('DDI coverage')
    for s in swaps.values():
        a,b,c,d = (s.get('STEP_'+k) for k in ('DRAW_AND_SWAP','BUFFER_SWAP_POST_SUBMIT',
                                               'FINISH_BUFFER_SWAP','SWAP_BUFFERS_ACK'))
        if None in (a,b,c,d) or not lo<=a<hi or not a<=b<=c<=d:
            continue
        post.append(c-b)
        ack.append(d-a)
        overlap.append(sum(max(0,min(y,c)-max(x,b)) for x,y in presents if x<c and y>b))
    selected = set(exact)
    out.writerow(['source_us','frame_us','deadline_us','prior_dwm_sample_us','video_update'])
    for t,f,d in subset:
        i = bisect_right(blank,t)
        out.writerow([t,f,d,blank[i-1] if i else '',int((t,f,d) in selected)])
    return dict(window_s=[6,30], source=gaps([t for t,f,d in subset]),
                frame=gaps([f for t,f,d in subset]), video=gaps(deadlines),
                matched=len(exact), updates=len(deadlines),
                source_to_frame=stats([t-f for t,f,d in subset]),
                sampled_vblank=gaps([t for t in blank if lo<=t<hi]),
                draw_ack=stats(ack), post_finish=stats(post), present_overlap=stats(overlap),
                ddi_present=stats([b-a for a,b in presents if lo<=a<hi]),
                drops=sum(e['args']['count'] for e in events
                          if e['name']=='VideoFramesDropped' and lo<=e['ts']<hi))


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('viz','dwm','ddi','timeline'):
        p.add_argument(key,type=Path)
    a=p.parse_args()
    with a.dwm.open() as dwm, a.ddi.open() as ddi, a.timeline.open('w',newline='') as out:
        print(json.dumps(analyze(json.loads(a.viz.read_bytes())['traceEvents'],
                                 csv.DictReader(dwm), csv.DictReader(ddi),csv.writer(out)),indent=2))
