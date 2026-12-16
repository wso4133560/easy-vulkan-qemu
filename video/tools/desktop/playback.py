"""Summarize one condition of complete first/repeat plays against a fixed reference."""
import argparse
from decimal import Decimal, ROUND_CEILING
import json
import math
from pathlib import Path

import numpy as np

from delivery import transitions
from evidence import read_ids


def read_canvas(path, frames):
    windows = json.loads((path/'content.json').read_bytes())['canvas']
    rows = read_ids(path/'canvas.csv')
    if len(windows) != 2 or not rows:
        raise ValueError('expected two canvas windows')
    for a, b in zip(rows, rows[1:]):
        if (a['seq']+1 != b['seq'] or b['sample_us'] < a['sample_us']
                or b['detail'] < a['detail']):
            raise ValueError('broken canvas sequence')
    result = []
    last = -1
    for w in windows:
        start, end = w['seq_start'], w['seq_end']
        span = [r for r in rows if start <= r['seq'] <= end]
        if (not span or start <= last or span[0]['seq'] != start or span[-1]['seq'] != end
                or (span[0]['sample_us'], span[-1]['sample_us']) != (w['start'], w['end'])
                or (span[0]['frame'], span[-1]['frame']) != (w['first'], w['last'])):
            raise ValueError('invalid canvas boundaries')
        last = end
        samples = np.array([(r['sample_us'],) for r in span], dtype=[('sample', 'i8')])
        audit = transitions(samples, [r['frame'] for r in span], 0, frames-1)
        gaps = [h[2] for h in audit['holds']]
        if (not audit['unique'] or any(w[k] != audit[k] for k in ('unique', 'unknown', 'missing'))
                or w['reversed'] != [list(x) for x in audit['reversed']]
                or w['max_hold'] != max(gaps, default=None)):
            raise ValueError('canvas observation does not match content.json')
        result.append(dict(canvas=audit['unique'], unknown=audit['unknown'],
                           reverse=len(audit['reversed']), gaps_us=gaps))
    return result


def collect_quality(run, width_ms, buckets):
    """Record when an increase was first observed, never back-date a missing frame.

    Interior boundaries belong to the next bin. A terminal observation at
    duration stays in the last bin. Sparse counters keep long clips bounded.
    """
    clock = run['mediaClock']
    if not clock:
        raise ValueError('no playback quality samples')
    # Use the JSON decimal time to avoid moving e.g. 1.001 s across 1001 ms.
    end = Decimal(str(run['duration'])) * 1000 / width_ms
    final_bin = int(end.to_integral_value(rounding=ROUND_CEILING)) - 1
    last_bin = None
    last_time = position = total = dropped = 0
    for sample in clock:
        start, current, stop, count, skipped = sample[:5]
        if (not all(type(x) in (int, float) and math.isfinite(x)
                    for x in (start, current, stop))
                or not last_time <= start <= stop or not position <= current <= run['duration']
                or type(count) is not int or type(skipped) is not int
                or not total <= count <= run['total'] or not dropped <= skipped <= count):
            raise ValueError('invalid or decreasing playback quality sample')
        index = min(int(Decimal(str(current)) * 1000 / width_ms), final_bin)
        if skipped > dropped:
            key = index * width_ms
            row = buckets.setdefault(key, dict(start_ms=key, dropped=0, uncertain=0))
            row['dropped'] += skipped - dropped
            if last_bin != index:
                row['uncertain'] += skipped - dropped
        last_bin = index
        last_time, position, total, dropped = stop, current, count, skipped
    if (total, dropped) != (run['total'], run['dropped']):
        raise ValueError('playback quality samples disagree with final counters')


def report(paths, frames, no_viewer=False, *, quality_ms=None):
    """Pool intervals within each play only. Edges and repeats count once per play."""
    if frames <= 0 or not paths or len({p.resolve() for p in paths}) != len(paths):
        raise ValueError('a positive frame count and distinct session directories are required')
    plays = [dict(play=i, total=0, dropped=0, zero_drop=0) for i in (1, 2)]
    if quality_ms is not None and (type(quality_ms) is not int or quality_ms <= 0):
        raise ValueError('quality window must be a positive number of milliseconds')
    quality = [{}, {}]
    holds = [[], []]
    source = None
    for path in paths:
        try:
            page = json.loads((path/'page.json').read_bytes())
            if (page.get('error') or page['forcePaint'] or page['paints'] or not page['visibility']
                    or any(v[2] != 'visible' for v in page['visibility']) or len(page['runs']) != 2):
                raise ValueError('expected two visible plays without forced painting')
            if no_viewer:
                if any((path/k).exists() for k in ('client', 'canvas.csv', 'content.json')):
                    raise ValueError('viewer evidence in a no-viewer session')
            else:
                viewer = read_canvas(path, frames)
            for i, (run, dst) in enumerate(zip(page['runs'], plays)):
                dims = run['width'], run['height'], run['duration']
                if (not all(math.isfinite(x) and x > 0 for x in dims)
                        or (source is not None and dims != source)):
                    raise ValueError('inconsistent dimensions or media duration')
                source = dims
                drops = run['dropped']
                if (run['index'] != i+1 or not run['ended'] or run['total'] != frames
                        or type(drops) is not int or not 0 <= drops <= frames):
                    raise ValueError('incomplete playback or invalid frame counts')
                dst['total'] += frames
                dst['dropped'] += drops
                dst['zero_drop'] += int(drops == 0)
                if quality_ms is not None:
                    collect_quality(run, quality_ms, quality[i])
                if not no_viewer:
                    for k in ('canvas', 'unknown', 'reverse'):
                        dst[k] = dst.get(k, 0) + viewer[i][k]
                    holds[i].extend(viewer[i]['gaps_us'])
        except (OSError, KeyError, IndexError, TypeError, ValueError) as exc:
            raise ValueError(f'{path}: {exc}') from exc
    for dst, gaps in zip(plays, holds):
        dst['drop_pct'] = 100 * dst['dropped'] / dst['total']
        if not no_viewer:
            # No interpolation through unknown pixels, idle time or different runs.
            dst['visible_fps'] = dst['canvas'] / (len(paths) * source[2])
            dst['p95_ms'] = float(np.percentile(gaps, 95))/1000 if gaps else None
            dst['max_ms'] = max(gaps)/1000 if gaps else None
            dst['ge80'] = sum(g >= 80000 for g in gaps)
    result = dict(sessions=len(paths), width=source[0], height=source[1],
                  duration=source[2], source_frames=frames, plays=plays)
    if quality_ms is not None:
        result['quality_ms'] = quality_ms
        for dst, buckets in zip(plays, quality):
            dst['quality'] = [buckets[k] for k in sorted(buckets)]
    return result


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('paths', nargs='+', type=Path, help='session directories for one condition')
    ap.add_argument('--frames', required=True, type=int, help='number of frames in the source')
    ap.add_argument('--no-viewer', action='store_true', help='require page data without any viewer')
    ap.add_argument('--quality-ms', type=int, metavar='N',
                    help='group increases in the page drop counter by N ms of media time')
    args = ap.parse_args()
    try:
        out = report(args.paths, args.frames, args.no_viewer, quality_ms=args.quality_ms)
    except ValueError as e:
        ap.error(str(e))
    print(json.dumps(out, indent=2, allow_nan=False))
