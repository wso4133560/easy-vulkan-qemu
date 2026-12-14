"""Attribute window export time without summing nested driver calls.

Analyse the D3D11 shared-window path. Reject partial/ambiguous captures instead
of inferring a hit from texture dimensions or reusing a different window ID.
"""
import argparse
import json
from collections import defaultdict
from pathlib import Path

import venus_timeline as vt


def check_order(parent, stages):
    end = parent['start']
    for child in stages:
        if (child['thread'] != parent['thread'] or
                not end <= child['start'] <= child['end'] <= parent['end']):
            raise ValueError('unordered, overlapping or foreign child')
        end = child['end']


def collect(events):
    groups, prepared, used = defaultdict(dict), {}, set()
    for e in events:
        k = e['kind']
        if k not in (50, 51, 52) and not 134 <= k <= 144:
            continue
        key = e['pid'], e['seq']
        if min(key) <= 0 or not e['thread']:
            raise ValueError('invalid process or work id')
        if k == 143:
            if key in prepared:
                raise ValueError('duplicate prefetch')
            prepared[key] = e
        else:
            if k in groups[key] or e['session'] != 1:
                raise ValueError('duplicate or failed export')
            groups[key][k] = e
    if not groups:
        raise ValueError('missing exports')
    rows = []
    for (pid, seq), g in groups.items():
        hit = 144 in g
        pending = g.get(141, {}).get('info')
        required = {50, 51, 52, 134, 135, 136, 137, 138, 141}
        required.update({144} if hit else {139, 140})
        if pending:
            required.add(142)
        if set(g) != required or pending not in (0, 1):
            raise ValueError('incomplete or inconsistent export')
        exp, alloc, res = g[50], g[51], g[52]
        for e in (alloc, res):
            if any(e[k] != exp[k] for k in ('thread', 'info', 'aux')):
                raise ValueError('window identity changed')
        if not exp['end'] <= alloc['start'] <= alloc['end'] <= res['start']:
            raise ValueError('invalid registration sequence')
        check_order(exp, [g[k] for k in (134, 135, 136, 137, 138, 144 if hit else 139)])
        check_order(res, [g[141], g[142]] if pending else [g[141]])
        pre = None
        if hit:
            key = pid, g[144]['view']
            pre = prepared.get(key)
            if (not pre or key in used or pre['session'] != 1 or pre['end'] > exp['start']
                    or any(pre[k] != exp[k] for k in ('info', 'aux'))):
                raise ValueError('foreign, unfinished or reused prefetch')
            used.add(key)
        else:
            check_order(g[139], [g[140]])
        rows.append(dict(pid=pid, seq=seq, thread=exp['thread'], start=exp['start'],
                         width=exp['info'], height=exp['aux'], end=res['end'],
                         hit=hit, prefetch_us=pre['us'] if pre else None,
                         pending=bool(pending),
                         **{vt.STAGES[k].replace('-', '_') + '_us': g[k]['us'] if k in g else 0
                            for k in (50, 51, 52, *range(134, 143), 144)}))
    return sorted(rows, key=lambda r: r['start'])


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('trace', type=Path)
    args = p.parse_args()
    print(json.dumps(collect(vt.events(args.trace.read_bytes())), indent=2))
