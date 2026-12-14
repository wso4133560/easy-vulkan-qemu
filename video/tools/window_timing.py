"""Correlate WDDM history completions and DWM surface updates using guest QPC.

A history notification is not a pixel read. 'next_poll' is an upper-level
scheduling observation only. Do not assign a composition frame by proximity.
"""
import argparse
from collections import defaultdict
import csv
import json
import math
from pathlib import Path

import venus_timeline as vt


def read_etw(path):
    with path.open(encoding='utf-8-sig') as f:
        return [{k: v if k=='kind' else int(v) for k,v in e.items()} for e in csv.DictReader(f)]


def index_etw(events):
    by_thread = defaultdict(list)
    by_surface = defaultdict(list)
    active, finished = {}, {}
    dwm = {e['pid'] for e in events if e['kind']=='schedule'}
    if len(dwm)!=1:
        raise ValueError('need a single DWM instance')
    polls = []
    for e in sorted(events, key=lambda r:r['us']):
        kind = e['kind']
        by_thread[e['pid'],e['tid']].append(e)
        token = e['token']
        if kind in ('history','history-detail'):
            if not token or token in active:
                raise ValueError('ambiguous history token')
            active[token]=e
        elif kind=='history-info' and token in active:
            old=active.pop(token)
            finished[id(old)]=e['us']
        elif kind in ('state','update','surface'):
            if e['surface'] and e['count']>=0:
                by_surface[e['surface'],e['count'],e['bind']].append(e)
        elif kind=='get-history' and e['pid'] in dwm:
            polls.append(e['us'])
    return by_thread, by_surface, finished, dwm, polls


def analyze(events, etw):
    threads,surfaces,finished,dwm,polls=index_etw(etw)
    frames=defaultdict(dict)
    for e in events:
        if e['kind'] in (13,43,94,114):
            raise ValueError('mixed or failed handoff')
        if e['kind'] not in (92,97,100,105,113,115,116,117,118,119,120,121,122,123):
            continue
        k=tuple(e[f] for f in ('pid','session','seq','view'))
        if e['kind'] in frames[k]:
            raise ValueError('duplicate frame marker')
        frames[k][e['kind']]=e
    if not frames:
        raise ValueError('missing frames')
    used=set()
    result=[]
    for (pid,stream,seq,n), g in frames.items():
        if not {92,97,100,105,113,115}<=g.keys() or any(g[k]['aux']!=1 for k in (92,113,115)):
            raise ValueError('incomplete or failed lease')
        ret,shape=g[92],g[97]
        if min(pid,stream,seq,n)<=0 or not ret['thread'] or any(
                g[k]['thread']!=ret['thread'] for k in (97,100,105,113,115)):
            raise ValueError('invalid ownership')
        a,b=ret['start'],g[105]['start']
        if not g[115]['end']<=a<=b<=ret['end']<=g[113]['start']:
            raise ValueError('invalid callback markers')
        marks=[e for e in threads[pid,ret['thread']] if a<=e['us']<=b]
        history=[e for e in marks if e['kind'] in ('history-detail','history')]
        wins=[e for e in marks if e['kind']=='surface']
        if (len(history)!=1 or sum(e['kind']=='present' for e in marks)!=1 or len(wins)>1
                or any(e['kind']=='cancel' for e in marks)):
            raise ValueError('ambiguous callback')
        hx=history[0]
        if id(hx) in used or id(hx) not in finished:
            raise ValueError('reused or incomplete history')
        used.add(id(hx))
        start=hx['us']
        done=finished[id(hx)]
        row=dict(pid=pid,stream=stream,seq=seq,generation=n,width=shape['info'],height=shape['aux'],
                 model=hx['value'],history_us=start,info=done-start,returned=ret['end']-start,
                 next_poll=next((p-start for p in polls if p>=done),None),
                 surface=None,count=None,bind=None,completed=None,in_frame=None,update=None,
                 confirmed=None,retired=None,discarded=None,delay=None,wait_status=None,
                 signal_begin=None,signal_end=None,signal_status=None,write=None,error=None)
        row.update(dxgi_stop=None,write_begin=None,marker=None,mode=None)
        # Only use a complete enclosing DXGI call on the same thread.
        calls=[e for e in threads[pid,ret['thread']] if e['kind'] in ('dxgi-start','dxgi-stop')]
        prev=next((e for e in reversed(calls) if e['us']<=a),None)
        following=next((e for e in calls if e['us']>=a),None)
        if prev and prev['kind']=='dxgi-start' and following and following['kind']=='dxgi-stop':
            if following['us']<ret['end']:
                raise ValueError('overlapping DXGI boundaries')
            row['dxgi_stop']=following['us']-start
        if wins:
            key=tuple(wins[0][k] for k in ('surface','count','bind'))
            related=surfaces[key]
            if sum(e['kind']=='surface' for e in related)!=1 or not key[0] or key[1]<0:
                raise ValueError('duplicate or unknown window identity')
            row['surface'],row['count'],row['bind']=key
            for e in related:
                if e['kind']=='surface' or e['pid'] not in dwm:
                    continue
                name='update' if e['kind']=='update' else {2:'completed',3:'in_frame',4:'confirmed',
                                                         5:'retired',6:'discarded'}.get(e['value'])
                if name:
                    if row[name] is not None or e['us']<a:
                        raise ValueError('duplicate or misordered DWM state')
                    row[name]=e['us']-start
        if 116 in g:
            row.update(delay=g[116]['info'],wait_status=g[116]['aux'])
        if 117 in g:
            row.update(signal_begin=g[117]['start']-start,signal_end=g[117]['end']-start,
                       signal_status=g[117]['aux'])
        if 116 in g and (g[116]['thread']!=ret['thread'] or not a<=g[116]['start']<=g[116]['end']<=start):
            raise ValueError('wait not on the present thread before history')
        if 119 not in g and ((116 in g and g[116]['aux']==0) != (117 in g)):
            raise ValueError('missing or unexpected signal')
        if 117 in g and (g[116]['info']!=g[117]['info'] or g[116]['end']>g[117]['start']):
            raise ValueError('signal does not follow wait')
        if 120 in g:
            row.update(mode=2,marker=g[120]['end']-start)
        row.update(left=None,top=None,right=None,bottom=None)
        if 121 in g:
            lo,hi=g[121]['info'],g[121]['aux']
            left,top,right,bottom=lo & 65535,lo>>16,hi & 65535,hi>>16
            if (122 not in g or g[121]['thread']!=ret['thread'] or g[121]['end']>g[122]['start']
                    or not (left<right<=row['width'] and top<bottom<=row['height'])):
                raise ValueError('invalid producer bounds')
            row.update(left=left,top=top,right=right,bottom=bottom)
        if 122 in g:
            mode=g[122]['info']
            if g[122]['aux']!=1 or mode not in (4,5,6) or g[122]['end']>start:
                raise ValueError('image marker failed')
            if (mode==5)!=(116 in g) or (mode!=4)!=(123 in g):
                raise ValueError('incomplete image control')
            row.update(mode=mode,marker=g[122]['end']-start)
        elif 123 in g:
            raise ValueError('missing image marker')
        if 118 in g or 123 in g:
            write=g.get(118,g.get(123))
            if write['aux']!=1 or (118 in g and 123 in g):
                raise ValueError('invalid delayed write')
            if 118 in g and 117 not in g:
                raise ValueError('unguarded private target')
            if 123 in g and (write['info']!=row['mode'] or g[122]['end']>write['start']):
                raise ValueError('mismatched image restore')
            if 117 in g and (write['end']>g[117]['start'] or write['thread']!=g[117]['thread']):
                raise ValueError('signal before verified write')
            row.update(write_begin=write['start']-start,write=write['end']-start)
        if 119 in g:
            row['error']=g[119]['info']
        result.append(row)
    return sorted(result,key=lambda x:x['history_us'])



def summarize(rows):
    out={}
    for m,d in sorted({(r['model'],r['delay']) for r in rows},key=str):
        z=[r for r in rows if r['model']==m and r['delay']==d]
        q=dict(n=len(z),windows=sum(r['surface'] is not None for r in z),
               wait_ok=sum(r['wait_status']==0 for r in z),
               signal_ok=sum(r['signal_status']==0 for r in z),
               errors=sum(r['error'] is not None for r in z))
        for key in ('info','returned','next_poll','completed','in_frame','update','confirmed',
                    'retired','discarded','dxgi_stop','signal_begin','signal_end','write_begin','write'):
            t=sorted(r[key] for r in z if r[key] is not None)
            if not t:
                continue
            q[key]=dict(n=len(t),p50=t[(len(t)-1)//2],p95=t[math.ceil(.95*len(t))-1],
                        before_write=sum(r[key] is not None and r['write_begin'] is not None
                                         and r[key]<r['write_begin'] for r in z),
                        before_signal=sum(r[key] is not None and r['signal_begin'] is not None
                                          and r[key]<r['signal_begin'] for r in z))
        out[f'{m}/{d}']=q
    return out


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trace',type=Path)
    parser.add_argument('etw',type=Path)
    parser.add_argument('--csv',type=Path)
    args=parser.parse_args()
    rows=analyze(vt.events(args.trace.read_bytes()),read_etw(args.etw))
    if args.csv:
        with args.csv.open('w',newline='') as dest:
            writer=csv.DictWriter(dest,fieldnames=rows[0])
            writer.writeheader()
            writer.writerows(rows)
    print(json.dumps(summarize(rows),indent=2))
