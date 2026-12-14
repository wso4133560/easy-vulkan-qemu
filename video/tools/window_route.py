"""Join a graphics-only ETW capture with EVQ PresentCb brackets on guest QPC."""
import argparse
import csv
from collections import Counter, defaultdict
import json
from pathlib import Path

import venus_timeline as vt


def analyze(events, rows):
    # The 92 interval also covers diagnostic work and amortized processing.
    # Use the end of pre-probe and start of post-probe as the narrower bracket.
    keys = ('pid', 'session', 'seq', 'view')
    brackets = defaultdict(dict)
    for e in events:
        if e['kind'] in (13, 43, 94, 114):
            raise ValueError('mixed or failed frame')
        if e['kind'] in (92, 97, 104, 105):
            g = brackets[tuple(e[k] for k in keys)]
            if e['kind'] in g:
                raise ValueError('duplicate callback marker')
            g[e['kind']] = e
    if not brackets:
        raise ValueError('no callbacks')
    by_thread = defaultdict(list)
    for r in rows:
        by_thread[int(r['pid']), int(r['tid'])].append((int(r['us']), r['kind'], int(r['value'])))
    groups = Counter()
    sizes = defaultdict(Counter)
    seen = Counter()
    timed = []
    models = Counter()
    history = []
    last = {}
    for key, g in sorted(brackets.items(), key=lambda pair: pair[1].get(92, {}).get('start', 0)):
        if set(g) != {92, 97, 104, 105}:
            raise ValueError('incomplete callback sample')
        r = g[92]
        thread = (r['pid'], r['thread'])
        a, b = r['start'], g[105]['start']
        if not (r['aux'] == 1 and all(e['thread']==r['thread'] for e in g.values()) and
                last.get(thread, 0) < a <= b <= r['end'] and g[104]['end'] <= a):
            raise ValueError('overlapping or unrelated callback')
        last[thread] = b
        marks = [(t, k, v) for t, k, v in by_thread[thread] if a <= t <= b]
        blits = [(t, v) for t, k, v in marks if k=='blit']
        cnt = Counter(k for _, k, _ in marks)
        seen.update(cnt)
        records = [(t, v) for t, k, v in marks if k in ('history','history-detail')]
        models.update(str(v) for t, v in records)
        if len(records)==1:
            history.append((records[0][0]-a, b-records[0][0]))
        if cnt['cancel']:
            label = 'cancel'
        elif cnt['flip'] and not blits:
            label = 'flip'
        elif len(blits)==1 and not cnt['flip'] and blits[0][1] in (0, 1):
            label = 'redirected' if blits[0][1] else 'not-redirected'
            timed.append((blits[0][0]-a, b-blits[0][0]))
        elif not blits and len(records)==1 and cnt['present']==1:
            # A PresentHistory token is not a hardware flip or a read fence.
            label = {2:'history-redirected-flip', 3:'history-redirected-blt',
                     7:'history-composition'}.get(records[0][1], 'unresolved')
        else:
            label = 'unresolved'
        groups[label] += 1
        sizes[f"{g[97]['info']}x{g[97]['aux']}"][label] += 1
    tids = {t for t in last}
    total = Counter(k for t in tids for _, k, _ in by_thread[t])
    return dict(callbacks=len(brackets), classes=dict(groups), by_extent=dict(sizes),
                history_models=dict(models),
                median_before_history_us=sorted(t[0] for t in history)[len(history)//2] if history else None,
                median_after_history_us=sorted(t[1] for t in history)[len(history)//2] if history else None,
                in_brackets=dict(seen), thread_totals=dict(total),
                median_before_blit_us=sorted(t[0] for t in timed)[len(timed)//2] if timed else None,
                median_after_blit_us=sorted(t[1] for t in timed)[len(timed)//2] if timed else None)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('avt', type=Path)
    parser.add_argument('csv', type=Path)
    args = parser.parse_args()
    with args.csv.open() as f:
        print(json.dumps(analyze(vt.events(args.avt.read_bytes()), csv.DictReader(f)), indent=2))
