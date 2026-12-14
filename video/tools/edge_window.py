"""Attribute windowed Map waits to the host copy and Edge composition timeline."""
import argparse
import csv
import json
from collections import defaultdict
from pathlib import Path
import re
import edge_selection as edge
import edge_readback as read
import venus_copy_clock as clock
import venus_timeline as vt


def join(rows, wait):
    """Return exactly one matching copy and one enclosing Present."""
    w, h = wait["info"], wait["aux"]
    group = [x for x in rows if all(x[k] == wait[k] for k in ('pid', 'view', 'seq'))]
    def get(name):
        return clock.unique([x for x in group if x['stage'] == name], name)
    if get('blt-wait') != wait:
        raise ValueError('mismatched map')
    sub = get('blt-submit')
    cpu = get('blt-copy')
    if (sub['info'], sub['aux']) != (w, h) or sub['end'] > wait['start'] or (
            cpu['aux'] != w*h*4 or cpu['start'] < wait['end'] or cpu['thread'] != wait['thread']):
        raise ValueError("invalid copy chain")
    present = clock.unique([x for x in rows if x['stage']=='present'
                            and x['pid']==wait['pid'] and x['thread']==sub['thread']
                            and x['start']<=sub['start']<=cpu['end']<=x['end']], 'present')
    return sub, cpu, present


def ownership(rows, sub, cpu, present):
    """Intervals from allocation lock to the first write and to post-Unlock publication."""
    def get(name):
        return clock.unique([x for x in rows if x['stage'] == name and
                             all(x[k] == sub[k] for k in ('pid','thread','view','seq','info','aux'))], name)
    lock = get('blt-lock')
    source = get('blt-source')
    if not (lock['session'] and present['start'] <= source['start'] <= sub['start']
            and sub['end'] <= lock['start'] <= lock['end'] <= cpu['start']
            and cpu['end'] <= source['end'] <= present['end']):
        raise ValueError('invalid lock or publication order')
    return dict(lock_us=lock['us'], before_write_us=cpu['start']-lock['end'],
                after_copy_us=source['end']-cpu['end'], release_us=source['end']-lock['end'])


def callback_table(stream):
    """Require adjacent Present, lock and callback records on the same thread."""
    threads = defaultdict(list)
    for item in stream:
        if item['stage'] in ('present', 'km-lock', 'km-present'):
            threads[item['pid'], item['thread']].append(item)
    table = {}
    # Sort a zero-duration lock before a callback at the same timestamp.
    priority = {'present': 0, 'km-lock': 1, 'km-present': 2}
    for items in threads.values():
        items.sort(key=lambda x: (x['start'], priority[x['stage']]))
        for present, lock, cb in zip(items, items[1:], items[2:]):
            if (present['stage'] == 'present' and lock['stage'] == 'km-lock'
                    and cb['stage'] == 'km-present' and present['end'] <= lock['start']
                    and lock['end'] <= cb['start']):
                table[id(present)] = cb
    return table


def commit_occupancy(events, rows, gpu, lo, hi):
    """Clip nested work to GPU main-thread DComp commits and a fixed time interval.

    A worker Map contributes only inside its unique owner Present. Counts for
    nested stages are deliberately not added together.
    """
    if hi <= lo:
        raise ValueError("empty observation window")
    commits = [(max(lo,x['ts']), min(hi,x['ts']+x['us']), x['tid']) for x in events
               if x['pid'] == gpu and x['gpu_main'] and x['name'] == edge.COMMIT
               and x['ts'] < hi and x['ts']+x['us'] > lo]
    active = [x for x in rows if x['pid'] == gpu and x['end'] > lo and x['start'] < hi]
    parents = [x for x in active if x['stage'] == 'present']
    spans = defaultdict(list)
    for x in active:
        name = x['stage']
        if name not in ('present', 'km-lock', 'km-present', 'blt-wait', 'blt-copy'):
            continue
        owner = x['thread']
        if name in ('blt-wait', 'blt-copy'):
            candidates = [p for p in parents if p['start'] <= x['start'] <= x['end'] <= p['end']]
            if len(candidates) != 1:
                raise ValueError("ambiguous blit owner")
            owner = candidates[0]['thread']
        for a,b,tid in commits:
            if owner != tid:
                continue
            left, right = max(x['start'],a), min(x['end'],b)
            if left < right:
                spans[name].append((left,right))
                if name == 'blt-wait':
                    spans[f"map_{x['info']}x{x['aux']}"].append((left,right))
    out = dict(commits=len(commits), commit_us=vt.union_us([(a,b) for a,b,_ in commits]))
    for key in ('present', 'km-lock', 'km-present', 'blt-wait', 'blt-copy'):
        spans.setdefault(key, [])
    out.update({key.replace('-','_')+'_us': vt.union_us(value) for key,value in spans.items()})
    return out


def analyze(events, page, data, bar, clocks, lines, width=960, height=540):
    rows = vt.events(data)
    lines = list(lines)  # reused for host identity, GPU markers and slow calls
    gpu = edge.unique(x['pid'] for x in events if x['name']=='SendBeginFrameDecision')
    host = edge.unique(m[1] for line in lines if (m := re.search(
        r'virgl_render_server\[(\d+)\]: vkr: VIDEO-EVIDENCE decode_cmds=', line)))
    plays = edge.analyze(events, page, rows)
    samples = list(read.anchors(data, bar, clocks))
    stamps = [s for s in clock.records(lines, {host}, 'stamp')
              if (s['width'], s['height']) == (width, height)]
    by_slot = {x['slot']: x for x in stamps}
    if len(stamps) != len(by_slot):
        raise ValueError('duplicate GPU marker')
    slow = [(s['start'],s['end']) for s in clock.records(lines,{host},'slow') if s['op']=='graphics']
    commits = [x for x in events if x['name']==edge.COMMIT and x['pid']==gpu and x['gpu_main']]
    callbacks = callback_table(rows)
    relevant = [x for x in rows if x['pid']==gpu and x['stage'] in
                ('blt-wait','blt-submit','blt-copy','blt-lock','blt-source','present')]
    groups = defaultdict(list)
    presents = []
    for x in relevant:
        if x['stage'] == 'present':
            presents.append(x)
        else:
            groups[x['view'],x['seq']].append(x)
    used = set()
    for play in plays:
        t = play['play_qpc_us']
        for wait in relevant:
            if wait['stage']!='blt-wait' or (wait['info'],wait['aux'])!=(width,height):
                continue
            if not t<=wait['start']<t+6000000:
                continue
            base = dict(play=play['index'], from_play_us=wait['start']-t, view=wait['view'],
                        seq=wait['seq'], pid=gpu, host_pid=int(host), map_us=wait['us'])
            try:
                group = groups[wait['view'],wait['seq']]
                sub,cpu,present = join(group+presents,wait)
                publication = ownership(group, sub, cpu, present)
                a,b = wait['start'],wait['end']
                left,right = present['start'],present['end']
                offset,radius,k = clock.bracket(samples,a)
                parts = read.split_map(sub,wait,stamps,offset,radius)
                slot = parts['slot']
                if slot is None or slot in used:
                    raise ValueError('missing or reused marker')
                used.add(slot)
                mark = by_slot[slot]
                def intersect(spans):
                    return clock.overlap(spans,a,b)
                overlap=intersect([(x['ts'],x['ts']+x['us']) for x in commits if x['tid'] == sub['thread']])
                jumps=intersect([(x['at_us']-x['selected_gap_us'],x['at_us'])
                                 for x in play['jumps'] if x['confirmed']])
                graphics=clock.overlap(slow,a*1000+offset,min(b*1000+offset,mark['record']))/1000
                cb = callbacks.get(id(present))
                yield dict(base, km_callback_us=cb['us'] if cb else None, worker=sub['thread']!=wait['thread'],
                           present_us=right-left, submit_to_map_us=a-sub['end'],
                           cpu_copy_us=cpu['us'], commit_us=overlap, jump_us=jumps,
                           graphics_us=graphics, anchors=k, **publication, **parts)
            except ValueError as ex:
                yield dict(base, rejected=str(ex))


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('trace', 'page', 'avt'):
        p.add_argument(key, type=Path)
    for key in ('clock', 'server'):
        p.add_argument(key, type=Path, nargs='?')
    for key,n in (('bar',0),('width',960),('height',540)):
        p.add_argument('--'+key,type=int,default=n)
    p.add_argument('--commits', action='store_true',
                   help='report DComp occupancy in the first second and the full play')
    args=p.parse_args()
    if args.commits:
        events = json.loads(args.trace.read_bytes())
        raw = vt.events(args.avt.read_bytes())
        plays = edge.analyze(events, json.loads(args.page.read_bytes()), raw)
        gpu = edge.unique(x['pid'] for x in events if x['name'] == 'SendBeginFrameDecision')
        report = []
        for play in plays:
            start = play['play_qpc_us']
            for seconds in (1, 6):
                metrics = commit_occupancy(events, raw, gpu, start, start + seconds*1000000)
                report.append(dict(play=play['index'], seconds=seconds, **metrics))
        print(json.dumps(report, allow_nan=False))
        raise SystemExit(0)
    if not args.clock or not args.server:
        p.error('clock and server are required for Map partitioning')
    with args.clock.open(encoding='utf-8', newline='') as f:
        rows=list(analyze(json.loads(args.trace.read_bytes()),json.loads(args.page.read_bytes()),
                          args.avt.read_bytes(),args.bar,csv.DictReader(f),
                          args.server.read_text(encoding='utf-8', errors='replace').splitlines(),args.width,args.height))
    print(json.dumps(rows,allow_nan=False))
