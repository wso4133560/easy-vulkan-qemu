"""Validate complete window pool captures. A private receipt is not a DWM fence."""
import argparse
from collections import Counter, defaultdict
import json
import math
from pathlib import Path

import venus_timeline as vt
import window_handoff

PRE = set(range(101, 105))
POST = set(range(105, 109))
RELOCK = set(range(109, 113))
COMMON = PRE | POST | {92, 97, 100, 113}
QUEUE = {90, 91, 93, 95, 98, 99}
SIGNALS = ('blt', 'flip', 'render', 'other', 'matched', 'generated', 'copied')


def groups(events):
    result = defaultdict(dict)
    for row in events:
        kind = row['kind']
        if kind in {13, 43, 89, 94, 114}:
            raise ValueError('failed or fallback frame')
        if kind < 90:
            continue
        key = tuple(row[k] for k in ('pid', 'session', 'seq', 'view'))
        if kind in result[key] or min(key) <= 0 or not row['thread'] or row['start'] > row['end']:
            raise ValueError('duplicate or invalid packet')
        result[key][kind] = row
    if not result:
        raise ValueError('missing trace')
    return result


def snapshot(g, first):
    return [g[i][name] for i in range(first, first+4) for name in ('info', 'aux')]


def observations(g, code, low, high, tid):
    if any(g[k]['thread'] != tid or not low <= g[k]['start'] <= g[k]['end'] <= high
           for k in range(code, code+4)):
        raise ValueError('probe outside the intended interval')
    a, b = snapshot(g, 101), snapshot(g, code)
    if any(x > y for x, y in zip(a[:7], b[:7])) or a[7] & ~b[7]:
        raise ValueError('counter or route flags regressed')
    return {k: int(x != y) for k, x, y in zip(SIGNALS, a, b)}


def probe(g, ready):
    ret = g[92]
    observations(g, 101, ready, ret['start'], ret['thread'])
    return observations(g, 105, ret['start'], ret['end'], ret['thread'])


def analyze(events):
    frames = groups(events)
    queued = any(90 in g for g in frames.values())
    receipts = window_handoff.analyze(events) if queued else []
    expected = COMMON | (QUEUE if queued else {115})
    if any(set(g) not in (expected, expected | RELOCK) for g in frames.values()):
        raise ValueError('mixed route or incomplete pool lease')
    if not queued and sum(e['kind'] == 38 for e in events) != len(frames):
        raise ValueError('non-pooled source or missing blt')
    counts, paths, relocks = Counter(), Counter(), Counter()
    timings = defaultdict(list)
    last, owners = {}, set()
    for (pid, stream, seq, n), g in sorted(frames.items(), key=lambda item: item[1][100]['start']):
        lease, shape, ret, release = (g[i] for i in (100, 97, 92, 113))
        owner, tid, idx = lease['info'], lease['thread'], ret['info']
        w, h = shape['info'], shape['aux']
        begin = g[90 if queued else 115]['start']
        ready = g[93 if queued else 115]['end']
        if (not owner or not (0 < w <= 4096 and 0 < h <= 4096 and w*h <= 2097152)
                or idx not in range(3) or release['info'] != idx
                or any(e['thread'] != tid for e in (shape, ret, release))
                or not begin <= lease['start'] <= lease['end'] <= shape['end'] <= ready
                or not ready <= ret['start'] <= ret['end'] <= release['start']
                or ret['aux'] != 1 or release['aux'] != 1):
            raise ValueError('invalid lease extent, lifetime, slot or owner')
        if not queued and (g[115]['info'] != idx or g[115]['aux'] != 1 or g[115]['thread'] != tid):
            raise ValueError('target was not written and unlocked')
        paths.update(probe(g, ready))
        prev = last.get((pid, stream))
        how = 0
        if prev:
            gen, prev_seq, slot, width, height, old_owner, old = prev
            if (n != gen+1 or seq <= prev_seq or (idx, w, h) != (slot, width, height)
                    or old[113]['end'] > begin or not RELOCK.issubset(old)):
                raise ValueError('stale, resized or concurrently reused target')
            relocks.update(observations(old, 109, shape['end'], g[98]['start'] if queued else ready, tid))
            how = 1 if old_owner == owner else 2
        elif n != 1:
            raise ValueError('missing initial lease')
        if lease['aux'] != how:
            raise ValueError('mislabeled resource transition')
        owners.add((pid, owner))
        last[pid, stream] = n, seq, idx, w, h, owner, g
        counts[how] += 1
        timings[f'{w}x{h}'].append(ret['end']-begin)
    if any(109 in item[-1] for item in last.values()):
        raise ValueError('relock without a successor')
    def extent(t):
        t = sorted(t)
        return dict(n=len(t), p50_us=t[(len(t)-1)//2], p95_us=t[math.ceil(.95*len(t))-1])
    return dict(route='pool-queue' if queued else 'pool', leases=len(frames), streams=len(last),
                owners=len(owners), cold=counts[0], same=counts[1], cross=counts[2],
                at_return=dict(paths), relocks=len(frames)-len(last), at_relock=dict(relocks),
                private_receipts=len(receipts), queued_before_write=sum(q['queued_before_write'] for q in receipts),
                present_before_write=sum(q['present_before_write'] for q in receipts),
                by_extent={k: extent(t) for k, t in timings.items()})


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trace', type=Path)
    print(json.dumps(analyze(vt.events(parser.parse_args().trace.read_bytes())), indent=2))
