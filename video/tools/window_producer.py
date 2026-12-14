"""Verify real GPU producer generations and, optionally, join WDDM history."""
import argparse
from collections import Counter, defaultdict
import csv
import json
from pathlib import Path

import venus_timeline as vt
import window_timing as wt


def collect(events):
    groups = defaultdict(dict)
    compatible = Counter()
    legacy = Counter()
    for e in events:
        kind = e['kind']
        if kind==130 and 1<=e['info']<=3:
            compatible[e['pid'],e['thread']]+=1
            continue
        if kind==38:
            legacy[e['pid'],e['thread']]+=1
        if kind in (13, 43, 94, 114, 119, 130):
            raise ValueError(f"failed or fallback event {kind}: {e['info']}, {e['aux']}")
        if kind < 124 or 134 <= kind <= 144:
            continue
        key = tuple(e[k] for k in ('pid','session','seq','view'))
        if min(key)<=0 or not e['thread'] or kind in groups[key]:
            raise ValueError('duplicate or invalid producer record')
        groups[key][kind] = e
    if not groups:
        raise ValueError('no direct submissions')
    if compatible!=legacy or any(e['kind'] in (92,115,118,122,123) for e in events):
        raise ValueError('unaccounted legacy or synthetic frames')
    if any(sum(e['kind']==k for e in events)!=sum(legacy.values()) for k in (27,28,41,42)):
        raise ValueError('unaccounted CPU readback')
    rows, previous = [], {}
    for (pid,stream,seq,gen), g in sorted(groups.items(), key=lambda item:item[1][124]['start'] if 124 in item[1] else 0):
        if set(g) not in ({124,125,126,128,131,132}, {124,125,126,127,128,131,132},
                          {124,125,126,128,131,132,133}):
            raise ValueError('incomplete producer')
        submit,wait,done,ret,bounds,cover = [g[k] for k in (124,125,126,128,131,132)]
        tid = submit['thread']
        if any(g[k]['thread']!=tid for k in (125,128,131,132)):
            raise ValueError('DDI call moved to another thread')
        if not submit['start']<=submit['end']<=ret['start']<=wait['start']<=wait['end']<=ret['end']:
            raise ValueError('invalid callback markers')
        if not done['aux']==ret['aux']==1 or wait['aux'] or wait['info'] not in (0,1,2):
            raise ValueError('failed GPU completion or presentation')
        flush = g.get(133)
        if flush and (wait['info'] != 0 or done['info'] or flush['thread'] != tid or
                      flush['info'] != 1 or flush['aux'] != 1 or
                      not done['start'] <= flush['start'] <= flush['end'] <= done['end']):
            raise ValueError('invalid Flush1 completion')
        if wait['info']==1:
            signal=g.get(127)
            if (not signal or not ret['info'] or signal['info']!=1 or signal['aux'] or
                    not wait['end']<=done['start']<=done['end']<=signal['start']<=signal['end']
                    or done['thread']!=signal['thread']):
                raise ValueError('invalid publication sequence')
            final = signal['end']
        else:
            if (127 in g or ret['info'] or done['thread']!=tid or
                    not wait['start']<=done['start']<=done['end']<=wait['end']):
                raise ValueError('invalid synchronous completion')
            final=done['end']
        last = previous.get((pid,stream), (0,0))
        if gen!=last[0]+1 or last[1]>submit['end']:
            raise ValueError('overlapping or stale generation')
        previous[pid,stream]=(gen,max(final,ret['end']))
        l,t,r,b = bounds['info']&65535,bounds['info']>>16,bounds['aux']&65535,bounds['aux']>>16
        w,h = submit['info'],submit['aux']
        if not (0<=l<r<=w and 0<=t<b<=h) or (not cover['info'] and (l,t,r,b)!=(0,0,w,h)):
            raise ValueError('invalid update bounds')
        rows.append(dict(pid=pid,tid=tid,stream=stream,seq=seq,gen=gen,width=w,height=h,
                         left=l,top=t,right=r,bottom=b,rects=cover['info'],conflicts=cover['aux'],
                         submitted=submit['end'],begin=ret['start'],wait_end=wait['end'],
                         route=wait['info'],complete=done['end'],flush_event=bool(flush),
                         wait_us=wait['end']-wait['start'],polls=done['info'],
                         notify=g[127]['start'] if 127 in g else None,returned=ret['end']))
    return rows

def join(rows, etw):
    threads, surfaces, finished, dwm, _ = wt.index_etw(etw)
    matched=set()
    for row in rows:
        thread=threads[row['pid'],row['tid']]
        window=[e for e in thread if row['wait_end']<=e['us']<=row['returned']]
        hx=[e for e in window if e['kind'] in ('history','history-detail')]
        wins=[e for e in window if e['kind']=='surface']
        if (len(hx)!=1 or id(hx[0]) in matched or id(hx[0]) not in finished or len(wins)>1
                or sum(e['kind']=='present' for e in window)!=1 or any(e['kind']=='cancel' for e in window)):
            raise ValueError('ambiguous WDDM callback')
        event=hx[0]
        matched.add(id(event))
        row.update(model=event['value'],history=event['us'],info=finished[id(event)],
                   in_frame=None,update=None,confirmed=None,dxgi_stop=None)
        if wins:
            key=tuple(wins[0][k] for k in ('surface','count','bind'))
            other=surfaces[key]
            if not key[0] or key[1]<0 or sum(e['kind']=='surface' for e in other)!=1:
                raise ValueError('surface alias')
            for e in other:
                if e['pid'] not in dwm:
                    continue
                name='update' if e['kind']=='update' else {3:'in_frame',4:'confirmed'}.get(e['value'])
                if name:
                    if row[name] is not None:
                        raise ValueError('duplicate DWM state')
                    row[name]=e['us']
        calls=[e for e in thread if e['kind'] in ('dxgi-start','dxgi-stop')]
        before=next((e for e in reversed(calls) if e['us']<=row['begin']),None)
        after=next((e for e in calls if e['us']>=row['begin']),None)
        if before and after and before['kind']=='dxgi-start' and after['kind']=='dxgi-stop':
            row['dxgi_stop']=after['us']
        ready=row['notify'] or row['complete']
        if any(row[k] is not None and row[k]<ready for k in ('info','in_frame','update','confirmed')):
            raise ValueError('published before ready')
    return rows


def summary(rows):
    def describe(items):
        return dict(frames=len(items),wait=sum(e['route']==1 for e in items),
                    synchronous=sum(e['route']==0 for e in items),
                    already_ready=sum(e['route']==2 for e in items),
                    callback_before_observed=sum(e['returned']<e['complete'] for e in items),
                    dxgi_seen=sum(e.get('dxgi_stop') is not None for e in items),
                    dxgi_before_observed=sum(e.get('dxgi_stop') is not None and
                                              e['dxgi_stop']<e['complete'] for e in items),
                    in_frame=sum(e.get('in_frame') is not None for e in items),
                    update=sum(e.get('update') is not None for e in items),
                    dirty=sum(e['rects']>0 for e in items),
                    partial=sum((e['left'],e['top'],e['right'],e['bottom'])!=
                                (0,0,e['width'],e['height']) for e in items),
                    conflicts=sum(e['conflicts'] for e in items))
    return {str(m):describe([e for e in rows if e.get('model')==m]) for m in {e.get('model') for e in rows}}


if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('trace',type=Path)
    ap.add_argument('etw',type=Path,nargs='?')
    ap.add_argument('--csv',type=Path)
    args=ap.parse_args()
    events=vt.events(args.trace.read_bytes())
    rows=collect(events)
    if args.etw:
        join(rows,wt.read_etw(args.etw))
    if args.csv:
        with args.csv.open('w',newline='') as f:
            writer=csv.DictWriter(f,fieldnames=rows[0])
            writer.writeheader()
            writer.writerows(rows)
    print(json.dumps(dict(direct=summary(rows),compatibility=dict(Counter(
        f"{e['info']}x{e['aux']}" for e in events if e['kind']==38))),indent=2))
