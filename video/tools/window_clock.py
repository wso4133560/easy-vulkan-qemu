"""Compare guest WDDM interrupts and browser selection on the guest QPC axis.

A phase match is temporal evidence, not an ID shared by Windows and Viz.
Use ETW's raw performance frequency and the paired precise interrupt-time
sample. No host wall clock, CPU TSC frequency, or fitted origin is used.
"""
import argparse
from bisect import bisect_right
from collections import defaultdict
import csv
import json
from pathlib import Path


def read_clock(path, stats):
    meta = {k: int(v) for k, v in (s.split('=') for s in stats.read_text().split())}
    if any(meta[k] for k in ('status', 'invalid', 'buffers_lost', 'events_lost')):
        raise ValueError('incomplete ETW trace')
    with path.open(newline='') as f:
        raw = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(f)]
    if not raw or len(raw) != meta['samples'] or meta['freq'] <= 0:
        raise ValueError('wrong ETW metadata')
    return convert(raw, meta['freq'])


def convert(raw, frequency):
    rows = []
    prev = None
    for e in raw:
        p = e['p']
        if (p <= 0 or e['mode'] not in (1, 2) or
                not 0 < e['grid'] <= e['target'] <= e['now'] < e['next'] or
                not 0 < e['callback'] <= e['wake'] <= e['clock'] <= e['notify']
                <= e['returned'] <= e['event_qpc']):
            raise ValueError('invalid tick or unsupported timer')
        if prev and (prev['tid'] != e['tid'] or e['seq'] != prev['seq'] + 1 or
                     e['mode'] != prev['mode'] or prev['p'] != p or
                     e['target'] != prev['next'] or e['notify'] <= prev['notify'] or
                     e['grid'] <= prev['grid'] or (e['grid'] - prev['grid']) % p):
            raise ValueError('discontinuous or mixed display clocks')
        u = {k: e[k] * 1_000_000 / frequency
             for k in ('callback', 'wake', 'notify', 'returned', 'clock')}
        target = u['clock'] + (e['target'] - e['now']) / 10
        rows.append(dict(seq=e['seq'], period=p / 10, target=target,
                         skipped=(e['grid'] - prev['grid']) // p - 1 if prev else 0,
                         guard=(e['target'] - e['grid']) / 10,
                         timer=u['callback'] - target, wake=u['wake'] - u['callback'],
                         flip=u['notify'] - u['wake'], notify=u['notify'],
                         call=u['returned'] - u['notify']))
        prev = e
    return rows

def correlate(ticks, viz, plays):
    """Only accept one preceding notification within half a physical period.
    Reject duplicate frame timestamps or duplicate claims on the same tick.
    Keep unpaired rows in the denominator. All returned times are in us.
    """
    starts = [t['notify'] for t in ticks]
    frames, claims = defaultdict(list), defaultdict(set)
    for f in viz:
        if f['kind'] != 'frame':
            continue
        frames[f['ts']].append(f)
        i = bisect_right(starts, f['frame']) - 1
        if i >= 0 and f['frame'] - starts[i] < ticks[i]['period'] / 2:
            claims[i].add(f['ts'])
    output = []
    for play in plays:
        jumps = {j['choices'][-1]['at']: j for j in play['jumps'] if j['confirmed']}
        prev = None
        for d in play['choices']:
            ts = d['frame_at']
            row = dict(play=play['index'], at=d['at'], pts=d['pts'], lo=d['lo'],
                       confirmed=d['at'] in jumps, frame_at=ts, matched=False)
            output.append(row)
            if len(frames[ts]) != 1 or d['lo'] is None:
                prev = None
                continue
            f, = frames[ts]
            i = bisect_right(starts, f['frame']) - 1
            if i < 0 or claims[i] != {ts} or ts < f['frame'] or d['at'] < ts:
                prev = None
                continue
            t = ticks[i]
            if abs(t['period'] - f['interval']) > 1:
                prev = None
                continue
            row.update(t, matched=True, sample=f['frame'] - t['notify'],
                       viz=ts - f['frame'], deadline=d['lo'] - f['frame'],
                       select=d['at'] - ts, tid=d['tid'], step=None)
            if prev and row['tid'] == prev['tid'] and t['seq'] > prev['seq']:
                row['step'] = t['seq'] - prev['seq']
                for k in ('pts', 'lo', 'target', 'timer', 'wake', 'flip', 'notify',
                          'sample', 'deadline', 'viz', 'select', 'at'):
                    row['delta_' + k] = row[k] - prev[k]
                # Delta(deadline) = target interval + change in five offsets.
                total = sum(row['delta_' + k] for k in
                            ('target', 'timer', 'wake', 'flip', 'sample', 'deadline'))
                if abs(total - row['delta_lo']) > .01:
                    raise ValueError('inconsistent clock decomposition')
            prev = row
    return output


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    for name in ('ticks', 'stats', 'numeric', 'report'):
        p.add_argument(name, type=Path)
    a = p.parse_args()
    rows = correlate(read_clock(a.ticks, a.stats),
                     json.loads(a.numeric.read_bytes())['viz'],
                     json.loads(a.report.read_bytes()))
    if not any(r['matched'] for r in rows):
        p.error('no matched samples')
    print(json.dumps(rows, indent=2))
