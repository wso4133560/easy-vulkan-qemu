"""Clip Edge-thread work and the associated readback worker to a measured gap."""
from pathlib import Path
from collections import defaultdict
from composition_handoff import read_rows, first_draw
from window_chain import write
import sys


def cover(spans,a,b):
    pos=a
    used=0.
    for left,right in sorted(spans):
        used+=max(0.,min(b,right)-max(left,pos))
        pos=max(pos,right)
    return used


def split(events,pid,tid,a,b):
    def time(rows):
        return cover([(r['a'],r['b']) for r in rows],a,b)
    own=[v for v in events if v['pid']==pid and v['tid']==tid and v['a']<b and v['b']>a]
    def select(stage,w,h):
        return [v for v in own if v["stage"]==stage and (v['info'],v['aux'])==(w,h)]
    small=select('backbuffer',32,32)
    main=select('backbuffer',1024,736)
    jobs=select('blt-source',32,32)
    waits=[]
    copies=[]
    for job in jobs:
        # The worker runs on another thread in the same process.
        nested=[v for v in events if v['pid']==pid and v['seq']==job['seq']
                and job['a']<=v['a']<=v['b']<=job['b']]
        maps=[v for v in nested if v['stage']=='blt-wait' and (v['info'],v['aux'])==(32,32)]
        if len(maps)>1:
            raise ValueError("ambiguous copy worker")
        if maps:
            waits.extend(maps)
            copies.extend(v for v in nested if v['stage']=='blt-copy' and
                          v['tid']==maps[0]['tid'] and v['aux']==4096)
    used=time(small+main+jobs)
    return dict(small_count=len(small),small_register=time(small),
                small_image=time(select("window-image",32,32)),
                blt_count=len(jobs),small_source=time(jobs),map_count=len(waits),
                map_span=time(waits),copy_count=len(copies),copy_ms=time(copies),
                main_register=time(main),covered=used,uncovered=max(0.,b-a-used),
                producer=time([v for v in own if v['stage']=='producer-return']),
                first_small=small[0]['a']-a if small else None,
                first_blt=jobs[0]['a']-a if jobs else None,
                first_map=waits[0]['a']-a if waits else None)


def analyze(history,current,dest):
    output=[]
    for root in (history,current):
        rows=defaultdict(list)
        for r in read_rows(root/'aligned/stages.csv'):
            rows[r['id'],r['play']].append(r)
        groups=defaultdict(list)
        for r in read_rows(root/'chain/resources.csv'):
            if root==current or r['play']==1:
                groups[r['id'],r['play']].append(r)
        markers={(r['id'],r['play']):r for r in read_rows(current/'handoff/intervals.csv')}
        for k,group in groups.items():
            target=first_draw(group)
            if not target:
                raise ValueError("no draw identity")
            a=target['submit']
            b=target['open_start']
            pid=target['pid']
            tid=target['tid']
            boundary=[('prior' if root==history else 'current',b)]
            if root==current:
                mark=markers[k]
                if mark['tag']!=target['key'] or mark['edge_tid']!=tid:
                    raise ValueError("different producer")
                if mark['commit_first'] is not None:
                    boundary.append(('commit',a+mark['commit_first']))
            for label,end in boundary:
                output.append(dict(phase=label,id=k[0],play=k[1],pid=pid,tid=tid,start=a,
                       end=end,interval=end-a,**split(rows[k],pid,tid,a,end)))
    write(dest,output)


if __name__=='__main__':
    analyze(*map(Path,sys.argv[1:]))
