"""Check two native windows against their own API, desktop and WDDM timings.

Each observation is one screen copy. A previous image before the update
becomes eligible is different from a regression after publication. Explicit
marker, other-window, mixed and late stale results always remain visible.
"""
import csv
from collections import Counter
from pathlib import Path


def read_samples(path: Path):
    with path.open(encoding='utf-8-sig') as f:
        return [{k: int(v) for k, v in r.items()} for r in csv.DictReader(f)]


def colour(window, version):
    return ((209 if window else 33) | ((20+3*version) << 8)
            | ((18+(version*71+window*31) % 219) << 16))


def classify(row, w, version, other_version):
    expected = colour(w, version)
    if row['expected'] != expected:
        raise ValueError('incorrect expected pixel')
    pixels = {row[k] for k in ('tl', 'tr', 'centre', 'bl', 'br')}
    if 0xff00ff in pixels:
        return 'marker' if len(pixels) == 1 else 'partial_marker'
    if len(pixels) != 1:
        return 'mixed'
    c = pixels.pop()
    if c == expected:
        return 'current'
    if version and c == colour(w, version-1):
        return 'previous'
    if c == colour(1-w, other_version):
        return 'other_window'
    return 'unknown'


def inspect(samples, frames, model, steps=30, require_bounds=True):
    if model not in (2, 7):
        raise ValueError('unsupported model')
    chain = [f for f in frames if f['model'] == model]
    if (len(chain) != 2+steps*2 or len(samples) != steps*12
            or len({r['pid'] for r in chain}) != 1):
        raise ValueError('missing native frames')
    stats = Counter()
    kinds = Counter()
    prior = 0
    for i, row in enumerate(samples):
        n, j, phase, w = i//12+1, i//6 % 2, i//2 % 3+1, i % 2
        if [row[k] for k in ('frame', 'updated', 'pass', 'window')] != [n, j, phase, w]:
            raise ValueError('sample out of order')
        q = chain[2*n+j]  # two initial presents, one per subsequent change
        t = q['history_us']
        if q['error'] is not None or q['wait_status'] not in (0, None) or q['signal_status'] not in (0, None):
            raise ValueError('failed gate')
        if require_bounds and q['mode'] in (4, 5, 6):
            if (q['left'] is None or q['right']-q['left'] != 320 or q['bottom']-q['top'] != 180):
                raise ValueError('unexpected update area')
        if not (row['begin'] <= t <= row['commit'] <= row['first'] <= row['last']
                and row['begin'] <= row['stop'] <= row['commit']):
            raise ValueError('unmatched API interval')
        if w:
            if any(row[k] != samples[i-1][k] for k in ('begin','stop','commit','first','last')):
                raise ValueError('not a common screen copy')
        else:
            if row['first'] < prior:
                raise ValueError('overlapping captures')
            prior = row['last']
        changed = w == j
        label = classify(row, w, n-int(w>j), n-int(1-w>j))
        role = 'changed' if changed else 'untouched'
        kinds[f'{phase}_{role}_{label}'] += 1
        if not changed and label != 'current':
            stats['neighbour_errors'] += 1
        if phase == 3 and label != 'current':
            stats['settled_errors'] += 1
        if label in ('marker', 'partial_marker'):
            stats['marker_samples'] += 1
        if label in ('other_window', 'mixed', 'unknown'):
            stats['unexpected_samples'] += 1
        if changed and q['write_begin'] is not None:
            if phase == 1:
                stats['api_before_write'] += int(row['commit'] < t+q['write_begin'])
            if row['last'] < t+q['write_begin']:
                stats['wholly_before_write'] += 1
                if label in ('marker', 'partial_marker'):
                    stats['marker_before_write'] += 1
            if row['first'] > t+q['write'] and label == 'previous':
                stats['previous_after_write'] += 1
            if q['confirmed'] is not None and row['first'] > t+q['confirmed'] and label != 'current':
                stats['incorrect_after_confirmation'] += 1
        if changed and phase == 3 and q['write'] is not None and row['first'] <= t+q['write']:
            raise ValueError('no observation after completion')
    return dict(updates=steps*2, points=5*len(samples), counts=dict(kinds), checks=dict(stats))

def main():
    import argparse
    import json
    import venus_timeline as vt
    import window_pool
    import window_timing as timing

    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('trace', type=Path)
    p.add_argument('etw', type=Path)
    p.add_argument('flip', type=Path)
    p.add_argument('surface', type=Path)
    p.add_argument('--mode', choices=('off','image-free','image-late'), required=True)
    args = p.parse_args()
    records = vt.events(args.trace.read_bytes())
    chain = timing.analyze(records, timing.read_etw(args.etw))
    if len(chain) != 124 or len({f['pid'] for f in chain}) != 2:
        raise ValueError('expected two unambiguous native processes')
    report = {}
    passed = True
    for model, path in ((2, args.flip), (7, args.surface)):
        rows = [f for f in chain if f['model'] == model]
        if [r['seq'] for r in rows] != list(range(1, 63)):
            raise ValueError('invalid generation sequence')
        lease = window_pool.analyze([e for e in records if e['pid']==rows[0]['pid'] and e['kind']<=115])
        if lease['leases'] != len(rows):
            raise ValueError('unmatched pool lease')
        result = inspect(read_samples(path), chain, model)
        report[model] = result
        stats = Counter(result['checks'])
        passed &= not (stats['neighbour_errors'] or stats['settled_errors'] or stats['unexpected_samples'])
        if args.mode == 'off':
            passed &= all(r['mode'] is None and r['wait_status'] is None and r['marker'] is None for r in rows)
        else:
            gated = args.mode == 'image-late'
            passed &= stats['api_before_write'] == 60
            passed &= all(r['mode']==(5 if gated else 6) and r['left'] is not None
                          and r['returned'] < r['write_begin'] for r in rows)
            if model == 2:
                passed &= all(r['dxgi_stop'] is not None and r['dxgi_stop'] < r['write_begin'] for r in rows)
            if gated:
                passed &= not (stats['marker_samples'] or stats['incorrect_after_confirmation'])
                passed &= stats['wholly_before_write'] > 0
                passed &= all(r['wait_status']==r['signal_status']==0 and r['info']>=r['signal_begin'] for r in rows)
                if model == 2:
                    passed &= all(r[k] is not None and r[k]>=r['signal_begin']
                                  for r in rows for k in ('in_frame','confirmed'))
            else:
                # A working negative control must visibly expose unfinished data.
                passed &= stats['marker_before_write'] > 0
    print(json.dumps(dict(expected_outcome=passed, models=report), indent=2))
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
